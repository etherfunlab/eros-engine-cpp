// SPDX-License-Identifier: MIT
#include "auth/jwt.hpp"

#include "config/env.hpp"
#include "log.hpp"
#include "panic.hpp"

#include "eros/core/json_read.hpp"
#include "eros/core/text.hpp"
#include "eros/llm/http_client.hpp"
#include "eros/llm/http_error.hpp"

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/param_build.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

namespace eros::server::auth {

namespace {

using core::json::DecodeFailure;
using core::json::JsonReader;

// The module of upstream's tracing events.
constexpr std::string_view kTarget = "eros_engine_cpp::auth::supabase";

// ── base64 0.22.1: `URL_SAFE_NO_PAD`, which jsonwebtoken decodes every part and key with ──────

struct Base64Error {
  enum class Kind : std::uint8_t { InvalidByte, InvalidLength, InvalidLastSymbol, InvalidPadding };
  Kind kind;
  std::size_t offset = 0;
  unsigned char byte = 0;
};

// `DecodeError`'s Display.
std::string to_string(const Base64Error& error) {
  switch (error.kind) {
  case Base64Error::Kind::InvalidByte:
    return std::format("Invalid symbol {}, offset {}.", error.byte, error.offset);
  case Base64Error::Kind::InvalidLength:
    return std::format("Invalid input length: {}", error.offset);
  case Base64Error::Kind::InvalidLastSymbol:
    return std::format("Invalid last symbol {}, offset {}.", error.byte, error.offset);
  case Base64Error::Kind::InvalidPadding:
    break;
  }
  return "Invalid padding";
}

// The URL-safe alphabet's value of `c`, or -1.
int morsel(unsigned char c) {
  if (c >= 'A' && c <= 'Z') {
    return c - 'A';
  }
  if (c >= 'a' && c <= 'z') {
    return c - 'a' + 26;
  }
  if (c >= '0' && c <= '9') {
    return c - '0' + 52;
  }
  if (c == '-') {
    return 62;
  }
  return c == '_' ? 63 : -1;
}

// `GeneralPurpose::decode` with no padding allowed and no trailing bits: the complete quads but
// the last, then the last one to four symbols, each error where base64 finds it first.
std::expected<std::string, Base64Error> b64_decode(std::string_view input) {
  using Kind = Base64Error::Kind;
  const auto byte_at = [&input](std::size_t i) { return static_cast<unsigned char>(input[i]); };
  const std::size_t rem = input.size() % 4;
  if (rem == 1 && byte_at(input.size() - 1) != '=' && morsel(byte_at(input.size() - 1)) < 0) {
    return std::unexpected(Base64Error{
        .kind = Kind::InvalidByte,
        .offset = input.size() - 1,
        .byte = byte_at(input.size() - 1),
    });
  }
  std::size_t quads = input.size() - rem;
  if (rem == 0) {
    quads = quads >= 4 ? quads - 4 : 0;
  }
  std::string out;
  out.reserve((input.size() / 4 * 3) + 3);
  for (std::size_t i = 0; i < quads; i += 4) {
    std::uint32_t accumulated = 0;
    for (std::size_t k = i; k < i + 4; ++k) {
      const int value = morsel(byte_at(k));
      if (value < 0) {
        return std::unexpected(
            Base64Error{.kind = Kind::InvalidByte, .offset = k, .byte = byte_at(k)});
      }
      accumulated = (accumulated << 6U) | static_cast<std::uint32_t>(value);
    }
    out += static_cast<char>(accumulated >> 16U);
    out += static_cast<char>((accumulated >> 8U) & 0xFFU);
    out += static_cast<char>(accumulated & 0xFFU);
  }

  std::array<std::uint32_t, 4> morsels{};
  std::size_t count = 0;
  std::size_t padding = 0;
  std::size_t first_padding = 0;
  unsigned char last_symbol = 0;
  for (std::size_t k = 0; quads + k < input.size(); ++k) {
    const unsigned char b = byte_at(quads + k);
    if (b == '=') {
      if (k < 2) {
        return std::unexpected(
            Base64Error{.kind = Kind::InvalidByte, .offset = quads + k, .byte = b});
      }
      if (padding == 0) {
        first_padding = k;
      }
      ++padding;
      continue;
    }
    if (padding > 0) {
      return std::unexpected(
          Base64Error{.kind = Kind::InvalidByte, .offset = quads + first_padding, .byte = '='});
    }
    last_symbol = b;
    const int value = morsel(b);
    if (value < 0) {
      return std::unexpected(
          Base64Error{.kind = Kind::InvalidByte, .offset = quads + k, .byte = b});
    }
    morsels.at(count++) = static_cast<std::uint32_t>(value);
  }
  if (!input.empty() && count < 2) {
    return std::unexpected(Base64Error{.kind = Kind::InvalidLength, .offset = quads + count});
  }
  if (padding > 0) {
    return std::unexpected(Base64Error{.kind = Kind::InvalidPadding});
  }
  const std::size_t tail = count * 6 / 8;
  std::uint32_t leftover =
      (morsels[0] << 26U) | (morsels[1] << 20U) | (morsels[2] << 14U) | (morsels[3] << 8U);
  const std::uint32_t mask = ~0U >> (tail * 8);
  if ((leftover & mask) != 0) {
    return std::unexpected(Base64Error{
        .kind = Kind::InvalidLastSymbol,
        .offset = quads + count - 1,
        .byte = last_symbol,
    });
  }
  for (std::size_t k = 0; k < tail; ++k) {
    out += static_cast<char>(leftover >> 24U);
    leftover <<= 8U;
  }
  return out;
}

// ── What serde reads ─────────────────────────────────────────────────────────────────────────────

constexpr std::array<std::string_view, 12> kAlgorithmNames = {
    "HS256", "HS384", "HS512", "ES256", "ES384", "RS256",
    "RS384", "RS512", "PS256", "PS384", "PS512", "EdDSA",
};

// The fields of a derived struct seen so far: a second one is serde's `duplicate field`.
class Seen {
public:
  // Whether `field` is new; it is seen from now on.
  bool first(std::string_view field) {
    if (std::ranges::find(fields_, field) != fields_.end()) {
      return false;
    }
    fields_.push_back(field);
    return true;
  }

  void mark(JsonReader& reader, std::string_view field) {
    if (!first(field)) {
      reader.duplicate_field(field);
    }
  }

private:
  std::vector<std::string_view> fields_;
};

// `Option<String>`.
std::optional<std::string> read_optional_string(JsonReader& reader) {
  if (reader.read_null()) {
    return std::nullopt;
  }
  return reader.read_string();
}

// `Option<Vec<String>>`.
void read_optional_strings(JsonReader& reader) {
  if (reader.read_null()) {
    return;
  }
  reader.begin_array("a sequence");
  while (reader.next_element()) {
    reader.read_string();
  }
}

// `read` over a value serde has buffered as `Content`, which it reads with no position of its own.
template <class F> auto read_buffered(std::string_view text, F read) {
  JsonReader reader(text, JsonReader::Source::Str, {.raw_value_key = false});
  auto value = read(reader);
  reader.end();
  return value;
}

// The name of a fieldless enum's variant as serde reads it from `Content`: a string, or a map of
// one entry whose value is unit (`null`, or an empty map).
std::string read_variant_name(JsonReader& reader) {
  if (reader.peek_value() != '{') {
    return reader.read_string("string or map");
  }
  reader.begin_object("string or map");
  auto name = reader.next_key();
  if (!name) {
    reader.fail("invalid value: map, expected map with a single key");
  }
  if (!reader.read_null()) {
    reader.begin_object("unit");
    if (reader.next_key()) {
      reader.fail("invalid type: map, expected unit");
    }
  }
  if (reader.next_key()) {
    reader.fail("invalid value: map, expected map with a single key");
  }
  return std::move(*name);
}

// jsonwebtoken's `Jwk`: `CommonParameters` and `AlgorithmParameters`, both `flatten`ed, so the
// object is buffered whole first. The common fields take their entries; the untagged enum of key
// types gets the rest, and its first variant that reads them is the key's.
struct Jwk {
  enum class Kind : std::uint8_t { EllipticCurve, Rsa, OctetKey, OctetKeyPair };
  std::optional<std::string> kid;
  // `alg` as written: a `KeyAlgorithm` wire name, or any other (`UNKNOWN_ALGORITHM`).
  std::optional<std::string> alg;
  Kind kind = Kind::OctetKey;
  // `x`, `y` / `n`, `e` / `k` / `x`.
  std::string first;
  std::string second;
};

// One variant of `AlgorithmParameters`: its `kty`, whether it has `crv`, and its string fields.
struct KeyVariant {
  Jwk::Kind kind;
  std::string_view kty;
  bool curve;
  std::array<std::string_view, 2> fields;
};

constexpr std::array<KeyVariant, 4> kKeyVariants = {
    {
        {.kind = Jwk::Kind::EllipticCurve, .kty = "EC", .curve = true, .fields = {"x", "y"}},
        {.kind = Jwk::Kind::Rsa, .kty = "RSA", .curve = false, .fields = {"n", "e"}},
        {.kind = Jwk::Kind::OctetKey, .kty = "oct", .curve = false, .fields = {"k", ""}},
        {.kind = Jwk::Kind::OctetKeyPair, .kty = "OKP", .curve = true, .fields = {"x", ""}},
    },
};

constexpr std::array<std::string_view, 4> kCurves = {"P-256", "P-384", "P-521", "Ed25519"};

using Entries = std::vector<std::pair<std::string, std::string_view>>;

// The variant's struct read from the buffered entries, or nothing when serde's derive refuses them.
std::optional<std::pair<std::string, std::string>> read_key_variant(const Entries& entries,
                                                                    const KeyVariant& variant) {
  try {
    Seen seen;
    bool kty = false;
    bool curve = false;
    std::array<std::optional<std::string>, 2> values;
    for (const auto& [key, text] : entries) {
      if (key == "kty") {
        if (!seen.first("kty") || read_buffered(text, read_variant_name) != variant.kty) {
          return std::nullopt;
        }
        kty = true;
      } else if (variant.curve && key == "crv") {
        if (!seen.first("crv") ||
            std::ranges::find(kCurves, read_buffered(text, read_variant_name)) == kCurves.end()) {
          return std::nullopt;
        }
        curve = true;
      } else {
        for (std::size_t i = 0; i < variant.fields.size(); ++i) {
          if (!variant.fields.at(i).empty() && key == variant.fields.at(i)) {
            if (!seen.first(variant.fields.at(i))) {
              return std::nullopt;
            }
            values.at(i) = read_buffered(text, [](JsonReader& r) { return r.read_string(); });
          }
        }
      }
    }
    if (!kty || (variant.curve && !curve) || (!variant.fields[1].empty() && !values[1])) {
      return std::nullopt;
    }
    if (const auto& first = values[0]) {
      return std::pair{*first, values[1].value_or("")};
    }
    return std::nullopt;
  } catch (const DecodeFailure&) {
    return std::nullopt;
  }
}

Jwk read_jwk(JsonReader& reader) {
  reader.begin_object("struct Jwk");
  Entries entries;
  while (auto key = reader.next_key()) {
    const std::string_view text = reader.buffer_value();
    entries.emplace_back(std::move(*key), text);
  }

  constexpr std::array<std::string_view, 8> kCommon = {
      "use", "key_ops", "alg", "kid", "x5u", "x5c", "x5t", "x5t#S256",
  };
  Jwk jwk;
  Seen seen;
  Entries rest;
  for (auto& [key, text] : entries) {
    if (std::ranges::find(kCommon, key) == kCommon.end()) {
      rest.emplace_back(std::move(key), text);
      continue;
    }
    seen.mark(reader, key);
    if (key == "alg") {
      jwk.alg = read_buffered(text, [](JsonReader& r) -> std::optional<std::string> {
        if (r.read_null()) {
          return std::nullopt;
        }
        return read_variant_name(r);
      });
    } else if (key == "kid") {
      jwk.kid = read_buffered(text, read_optional_string);
    } else if (key == "key_ops" || key == "x5c") {
      read_buffered(text, [](JsonReader& r) {
        read_optional_strings(r);
        return true;
      });
    } else {
      read_buffered(text, read_optional_string);
    }
  }
  for (const KeyVariant& variant : kKeyVariants) {
    if (auto values = read_key_variant(rest, variant)) {
      jwk.kind = variant.kind;
      jwk.first = std::move(values->first);
      jwk.second = std::move(values->second);
      return jwk;
    }
  }
  reader.fail("data did not match any variant of untagged enum AlgorithmParameters");
}

std::vector<Jwk> read_jwk_array(JsonReader& reader) {
  reader.begin_array("a sequence");
  std::vector<Jwk> keys;
  while (reader.next_element()) {
    keys.push_back(read_jwk(reader));
  }
  return keys;
}

// `JwkSet`.
std::vector<Jwk> read_jwk_set(JsonReader& reader) {
  if (!reader.begin_struct("struct JwkSet")) {
    if (!reader.next_element()) {
      reader.invalid_length(0, "struct JwkSet with 1 element");
    }
    auto keys = read_jwk_array(reader);
    reader.end_array();
    return keys;
  }
  std::optional<std::vector<Jwk>> keys;
  while (auto key = reader.next_key()) {
    if (*key == "keys") {
      if (keys) {
        reader.duplicate_field("keys");
      }
      keys = read_jwk_array(reader);
    } else {
      reader.skip_value();
    }
  }
  if (!keys) {
    reader.missing_field("keys");
  }
  return std::move(*keys);
}

// jsonwebtoken's `Header`, which `flatten`s its other members into a map of strings.
struct Header {
  Algorithm alg = Algorithm::HS256;
  std::optional<std::string> kid;
};

Header read_header(JsonReader& reader) {
  reader.begin_object("struct Header");
  constexpr std::array<std::string_view, 10> kStrings = {
      "typ", "cty", "jku", "x5u", "x5t", "x5t#S256", "url", "nonce", "enc", "zip",
  };
  Seen seen;
  std::optional<Algorithm> alg;
  std::optional<std::string> kid;
  while (auto key = reader.next_key()) {
    if (*key == "alg") {
      seen.mark(reader, "alg");
      alg = static_cast<Algorithm>(reader.read_unit_variant(kAlgorithmNames));
    } else if (*key == "kid") {
      seen.mark(reader, "kid");
      kid = read_optional_string(reader);
    } else if (*key == "jwk") {
      seen.mark(reader, "jwk");
      if (!reader.read_null()) {
        read_jwk(reader);
      }
    } else if (*key == "x5c" || *key == "crit") {
      seen.mark(reader, *key == "x5c" ? "x5c" : "crit");
      read_optional_strings(reader);
    } else if (const auto* const known = std::ranges::find(kStrings, *key);
               known != kStrings.end()) {
      seen.mark(reader, *known);
      read_optional_string(reader);
    } else {
      reader.read_string();
    }
  }
  if (!alg) {
    reader.missing_field("alg");
  }
  return {.alg = *alg, .kid = std::move(kid)};
}

// ── `ClaimsForValidation`'s `TryParse` ───────────────────────────────────────────────────────────

// Where serde_json's reader stands after reading the start of a value it then refuses: past the
// whole value (`ok` or not), or stuck inside it. jsonwebtoken's `TryParse` turns the refusal into
// "failed to parse", and the struct goes on from that place: from inside a value the next key can
// never be read, and the whole decode fails.
struct Stop {
  bool ok;
  std::size_t at;
};

// serde's `Content` read by serde_json 1.0.151 from bytes that its `IgnoredAny` already took:
// numbers must fit an `f64`, strings must hold no lone surrogate escape and be UTF-8, and nesting
// stops at the recursion limit. After a failure inside a container, each enclosing one reads its
// end (`end_seq`, `end_map`) where it stands and takes it only if it is there.
class ContentWalk {
public:
  ContentWalk(std::string_view text, int remaining_depth)
      : text_(text), remaining_depth_(remaining_depth) {}

  // Whether `ClaimsForValidation` can go on after the value: it was read, or its failure left the
  // reader at its end.
  bool recovers() {
    const Stop stop = value(0);
    return stop.ok || stop.at == text_.size();
  }

  Stop value(std::size_t i) {
    i = whitespace(i);
    switch (text_[i]) {
    case '"':
      return string(i);
    case 'n':
    case 't':
      return {.ok = true, .at = i + 4};
    case 'f':
      return {.ok = true, .at = i + 5};
    case '[':
    case '{':
      return container(i);
    default:
      break;
    }
    std::size_t end = i;
    while (end < text_.size() && std::string_view{"+-.0123456789eE"}.contains(text_[end])) {
      ++end;
    }
    return {.ok = core::json::parse_value_slice(text_.substr(i, end - i)).has_value(), .at = end};
  }

  // A string read as a `str` (serde_json's `parse_str` with validation). Only the UTF-8 check
  // looks at what it decodes, so a short escape stands for itself.
  Stop string(std::size_t i) {
    std::string decoded;
    std::size_t j = i + 1;
    const auto hex = [this, &j] {
      std::uint32_t n = 0;
      for (std::size_t k = 0; k < 4; ++k) {
        const auto c = static_cast<unsigned char>(text_[j + k]);
        const auto digit = static_cast<std::uint32_t>(c <= '9' ? c - '0' : (c | 0x20U) - 'a' + 10);
        n = (n << 4U) | digit;
      }
      j += 4;
      return n;
    };
    while (true) {
      const char c = text_[j];
      if (c == '"') {
        return {.ok = core::is_valid_utf8(decoded), .at = j + 1};
      }
      if (c != '\\') {
        decoded += c;
        ++j;
        continue;
      }
      const char escape = text_[j + 1];
      j += 2;
      if (escape != 'u') {
        decoded += escape;
        continue;
      }
      const std::uint32_t n = hex();
      if (n >= 0xDC00 && n <= 0xDFFF) {
        return {.ok = false, .at = j};
      }
      if (n < 0xD800 || n > 0xDBFF) {
        append_utf8(decoded, n);
        continue;
      }
      // A leading surrogate: anything but `\u` and a trailing one is refused once the character
      // after it has been taken.
      const char backslash = text_[j];
      ++j;
      if (backslash != '\\') {
        return {.ok = false, .at = j};
      }
      const char u = text_[j];
      ++j;
      if (u != 'u') {
        return {.ok = false, .at = j};
      }
      const std::uint32_t n2 = hex();
      if (n2 < 0xDC00 || n2 > 0xDFFF) {
        return {.ok = false, .at = j};
      }
      append_utf8(decoded, 0x10000 + (((n - 0xD800) << 10U) | (n2 - 0xDC00)));
    }
  }

private:
  Stop container(std::size_t i) {
    const bool object = text_[i] == '{';
    const char closer = object ? '}' : ']';
    if (--remaining_depth_ == 0) {
      return {.ok = false, .at = i};
    }
    std::size_t j = whitespace(i + 1);
    if (text_[j] != closer) {
      while (true) {
        if (object) {
          const Stop key = string(j);
          if (!key.ok) {
            return end_of(key.at, closer);
          }
          j = whitespace(key.at) + 1;
        }
        const Stop element = value(j);
        if (!element.ok) {
          return end_of(element.at, closer);
        }
        j = whitespace(element.at);
        if (text_[j] != ',') {
          break;
        }
        j = whitespace(j + 1);
      }
    }
    ++remaining_depth_;
    return {.ok = true, .at = j + 1};
  }

  // A container whose element failed at `at`: its end taken if it is there.
  [[nodiscard]] Stop end_of(std::size_t at, char closer) const {
    const std::size_t j = whitespace(at);
    return {.ok = false, .at = j < text_.size() && text_[j] == closer ? j + 1 : at};
  }

  [[nodiscard]] std::size_t whitespace(std::size_t i) const {
    while (i < text_.size() && std::string_view{" \t\n\r"}.contains(text_[i])) {
      ++i;
    }
    return i;
  }

  static void append_utf8(std::string& out, std::uint32_t c) {
    if (c < 0x80) {
      out += static_cast<char>(c);
    } else if (c < 0x800) {
      out += static_cast<char>(0xC0U | (c >> 6U));
      out += static_cast<char>(0x80U | (c & 0x3FU));
    } else if (c < 0x10000) {
      out += static_cast<char>(0xE0U | (c >> 12U));
      out += static_cast<char>(0x80U | ((c >> 6U) & 0x3FU));
      out += static_cast<char>(0x80U | (c & 0x3FU));
    } else {
      out += static_cast<char>(0xF0U | (c >> 18U));
      out += static_cast<char>(0x80U | ((c >> 12U) & 0x3FU));
      out += static_cast<char>(0x80U | ((c >> 6U) & 0x3FU));
      out += static_cast<char>(0x80U | (c & 0x3FU));
    }
  }

  std::string_view text_;
  int remaining_depth_;
};

// serde_json's recursion limit left inside the claims object.
constexpr int kDepthInClaims = 127;

// `ClaimsForValidation`'s `nbf`, read by a visitor that takes numbers only: a number or a literal
// is read whole, and so is a string unless a lone surrogate escape stops it inside; a container is
// refused as it opens, and then serde_json reads its end, which it finds only in an empty one.
bool nbf_recovers(std::string_view text) {
  switch (text.front()) {
  case '"':
    return ContentWalk(text, kDepthInClaims).string(0).at == text.size();
  case '[':
  case '{':
    return text.find_first_not_of(" \t\n\r", 1) == text.size() - 1;
  default:
    return true;
  }
}

// upstream's `Claims` and jsonwebtoken's `ClaimsForValidation`, both read from the same bytes: what
// either refuses is refused. `exp` must be an integer both `i64` and `u64` take; `nbf`, which is
// not validated, must leave the reader where it can go on; `iss` and `aud` are buffered and then
// dropped.
struct Claims {
  std::optional<std::string> sub;
  std::optional<std::int64_t> exp;
};

Claims read_claims(JsonReader& reader) {
  // A sequence is refused by one struct or the other whatever its length.
  reader.begin_object("struct Claims");
  Seen seen;
  Claims claims;
  while (auto key = reader.next_key()) {
    if (*key == "sub") {
      seen.mark(reader, "sub");
      claims.sub = read_optional_string(reader);
    } else if (*key == "exp") {
      seen.mark(reader, "exp");
      const core::Value exp = reader.read_value();
      if (!exp.is_number_unsigned() ||
          exp.get<std::uint64_t>() >
              static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        reader.fail("Invalid format for claim: exp");
      }
      claims.exp = static_cast<std::int64_t>(exp.get<std::uint64_t>());
    } else if (*key == "nbf") {
      seen.mark(reader, "nbf");
      if (!nbf_recovers(reader.skip_value())) {
        reader.fail("nbf");
      }
    } else if (*key == "iss" || *key == "aud") {
      seen.mark(reader, *key == "iss" ? "iss" : "aud");
      if (!ContentWalk(reader.skip_value(), kDepthInClaims).recovers()) {
        reader.fail(*key);
      }
    } else {
      reader.skip_value();
    }
  }
  return claims;
}

// ── The signature checks of jsonwebtoken's `rust_crypto` provider, with OpenSSL ────────────────

template <class T, void (*Free)(T*)> struct Deleter {
  void operator()(T* p) const { Free(p); }
};
using PkeyPtr = std::unique_ptr<EVP_PKEY, Deleter<EVP_PKEY, EVP_PKEY_free>>;
using PkeyCtxPtr = std::unique_ptr<EVP_PKEY_CTX, Deleter<EVP_PKEY_CTX, EVP_PKEY_CTX_free>>;
using MdCtxPtr = std::unique_ptr<EVP_MD_CTX, Deleter<EVP_MD_CTX, EVP_MD_CTX_free>>;
using BnPtr = std::unique_ptr<BIGNUM, Deleter<BIGNUM, BN_free>>;
using ParamBldPtr = std::unique_ptr<OSSL_PARAM_BLD, Deleter<OSSL_PARAM_BLD, OSSL_PARAM_BLD_free>>;
using ParamPtr = std::unique_ptr<OSSL_PARAM, Deleter<OSSL_PARAM, OSSL_PARAM_free>>;
using EcdsaSigPtr = std::unique_ptr<ECDSA_SIG, Deleter<ECDSA_SIG, ECDSA_SIG_free>>;

const unsigned char* bytes_of(std::string_view s) {
  return reinterpret_cast<const unsigned char*>(s.data());
}

BnPtr bignum(std::string_view big_endian) {
  return BnPtr(BN_bin2bn(bytes_of(big_endian), static_cast<int>(big_endian.size()), nullptr));
}

// A public key of `type` built from `params`, or none when OpenSSL refuses them.
PkeyPtr public_key(const char* type, OSSL_PARAM_BLD* build) {
  const ParamPtr params(OSSL_PARAM_BLD_to_param(build));
  const PkeyCtxPtr ctx(EVP_PKEY_CTX_new_from_name(nullptr, type, nullptr));
  EVP_PKEY* key = nullptr;
  if (!params || !ctx || EVP_PKEY_fromdata_init(ctx.get()) != 1 ||
      EVP_PKEY_fromdata(ctx.get(), &key, EVP_PKEY_PUBLIC_KEY, params.get()) != 1) {
    return nullptr;
  }
  return PkeyPtr(key);
}

// `EVP_DigestVerify` with `md` (none for Ed25519).
bool digest_verify(EVP_PKEY* key, const EVP_MD* md, std::string_view message,
                   std::string_view signature) {
  const MdCtxPtr ctx(EVP_MD_CTX_new());
  return ctx && EVP_DigestVerifyInit(ctx.get(), nullptr, md, nullptr, key) == 1 &&
         EVP_DigestVerify(ctx.get(), bytes_of(signature), signature.size(), bytes_of(message),
                          message.size()) == 1;
}

// `Hs256Verifier`: HMAC-SHA256 over the message, compared in constant time with a tag of its
// length.
bool hs256_verify(const DecodingKey& key, std::string_view message, std::string_view signature) {
  std::array<unsigned char, EVP_MAX_MD_SIZE> tag{};
  unsigned int length = 0;
  if (HMAC(EVP_sha256(), key.bytes.data(), static_cast<int>(key.bytes.size()), bytes_of(message),
           message.size(), tag.data(), &length) == nullptr) {
    return false;
  }
  return signature.size() == length &&
         CRYPTO_memcmp(tag.data(), signature.data(), signature.size()) == 0;
}

// `Rsa256Verifier`: rsa 0.9.10's `RsaPublicKey::new` checks first (a modulus of at most 4096 bits,
// odd and above the exponent; an odd exponent from 2 to 2^33 - 1), then PKCS#1 v1.5 with SHA-256.
bool rs256_verify(const DecodingKey& key, std::string_view message, std::string_view signature) {
  const BnPtr n = bignum(key.n);
  const BnPtr e = bignum(key.e);
  constexpr int kMaxModulusBits = 4096;
  constexpr auto kMaxExponent = (static_cast<BN_ULONG>(1) << 33U) - 1;
  if (!n || !e || BN_num_bits(n.get()) > kMaxModulusBits || BN_num_bytes(e.get()) > 8 ||
      BN_cmp(e.get(), n.get()) >= 0 || BN_is_odd(n.get()) == 0 || BN_is_odd(e.get()) == 0 ||
      BN_get_word(e.get()) < 2 || BN_get_word(e.get()) > kMaxExponent) {
    return false;
  }
  const ParamBldPtr build(OSSL_PARAM_BLD_new());
  if (!build || OSSL_PARAM_BLD_push_BN(build.get(), OSSL_PKEY_PARAM_RSA_N, n.get()) != 1 ||
      OSSL_PARAM_BLD_push_BN(build.get(), OSSL_PKEY_PARAM_RSA_E, e.get()) != 1) {
    return false;
  }
  const PkeyPtr pkey = public_key("RSA", build.get());
  return pkey && digest_verify(pkey.get(), EVP_sha256(), message, signature);
}

// `Es256Verifier`'s key: p256's `from_sec1_bytes` of `0x04 || x || y`, an uncompressed point on
// the curve.
PkeyPtr es256_key(const DecodingKey& key) {
  constexpr std::size_t kPointBytes = 65;
  if (key.bytes.size() != kPointBytes) {
    return nullptr;
  }
  const ParamBldPtr build(OSSL_PARAM_BLD_new());
  if (!build ||
      OSSL_PARAM_BLD_push_utf8_string(build.get(), OSSL_PKEY_PARAM_GROUP_NAME, SN_X9_62_prime256v1,
                                      0) != 1 ||
      OSSL_PARAM_BLD_push_octet_string(build.get(), OSSL_PKEY_PARAM_PUB_KEY, key.bytes.data(),
                                       key.bytes.size()) != 1) {
    return nullptr;
  }
  return public_key("EC", build.get());
}

// The JWS form of an ECDSA signature, `r || s` of 32 bytes each, as OpenSSL's DER.
bool es256_verify(EVP_PKEY* key, std::string_view message, std::string_view signature) {
  constexpr std::size_t kScalarBytes = 32;
  if (signature.size() != 2 * kScalarBytes) {
    return false;
  }
  EcdsaSigPtr sig(ECDSA_SIG_new());
  BnPtr r = bignum(signature.substr(0, kScalarBytes));
  BnPtr s = bignum(signature.substr(kScalarBytes));
  if (!sig || !r || !s || ECDSA_SIG_set0(sig.get(), r.get(), s.get()) != 1) {
    return false;
  }
  std::ignore = r.release();
  std::ignore = s.release();
  unsigned char* der = nullptr;
  const int length = i2d_ECDSA_SIG(sig.get(), &der);
  if (length <= 0) {
    return false;
  }
  const std::string encoded(reinterpret_cast<const char*>(der), static_cast<std::size_t>(length));
  OPENSSL_free(der);
  return digest_verify(key, EVP_sha256(), message, encoded);
}

// Where jsonwebtoken slices an Ed25519 key to its first 32 bytes, which panics for a shorter one,
// in the place upstream's image builds it.
constexpr std::string_view kEddsaSliceLocation =
    "/usr/local/cargo/registry/src/index.crates.io-1949cf8c6b5b557f/jsonwebtoken-10.4.0/src/crypto/"
    "rust_crypto/eddsa.rs:48:40";

using Family = DecodingKey::Family;

// `decode` from its algorithm check on: the verifier `alg` builds from `key` (jsonwebtoken refuses
// a key of another family), the signature's base64url, then the signature itself.
std::optional<AuthFailure> check_signature(Algorithm header_alg, Algorithm alg,
                                           const DecodingKey& key, std::string_view message,
                                           std::string_view signature_b64) {
  if (header_alg != alg) {
    return AuthFailure::Malformed;
  }
  PkeyPtr pkey;
  switch (alg) {
  case Algorithm::HS256:
    if (key.family != Family::Hmac) {
      return AuthFailure::Malformed;
    }
    break;
  case Algorithm::RS256:
    if (key.family != Family::Rsa) {
      return AuthFailure::Malformed;
    }
    break;
  case Algorithm::ES256:
    pkey = key.family == Family::Ec ? es256_key(key) : nullptr;
    if (!pkey) {
      return AuthFailure::Malformed;
    }
    break;
  default:
    // EdDSA, the one other algorithm a key is kept for.
    if (key.family != Family::Ed) {
      return AuthFailure::Malformed;
    }
    if (key.bytes.size() < 32) {
      throw RustPanic(
          std::format("range end index 32 out of range for slice of length {}", key.bytes.size()),
          kEddsaSliceLocation);
    }
    pkey = PkeyPtr(EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, bytes_of(key.bytes), 32));
    if (!pkey) {
      return AuthFailure::Malformed;
    }
  }
  const auto signature = b64_decode(signature_b64);
  if (!signature) {
    return AuthFailure::Malformed;
  }
  bool verified = false;
  switch (alg) {
  case Algorithm::HS256:
    verified = hs256_verify(key, message, *signature);
    break;
  case Algorithm::RS256:
    verified = rs256_verify(key, message, *signature);
    break;
  case Algorithm::ES256:
    verified = es256_verify(pkey.get(), message, *signature);
    break;
  default:
    verified = digest_verify(pkey.get(), nullptr, message, *signature);
  }
  if (!verified) {
    return AuthFailure::BadSignature;
  }
  return std::nullopt;
}

// `DecodingKey::from_jwk`.
std::expected<DecodingKey, Base64Error> from_jwk(const Jwk& jwk) {
  auto first = b64_decode(jwk.first);
  if (!first) {
    return std::unexpected(first.error());
  }
  switch (jwk.kind) {
  case Jwk::Kind::Rsa: {
    auto e = b64_decode(jwk.second);
    if (!e) {
      return std::unexpected(e.error());
    }
    return DecodingKey{.family = Family::Rsa, .bytes = {}, .n = std::move(*first), .e = *e};
  }
  case Jwk::Kind::EllipticCurve: {
    auto y = b64_decode(jwk.second);
    if (!y) {
      return std::unexpected(y.error());
    }
    return DecodingKey{.family = Family::Ec, .bytes = "\x04" + *first + *y, .n = {}, .e = {}};
  }
  case Jwk::Kind::OctetKeyPair:
    return DecodingKey{.family = Family::Ed, .bytes = std::move(*first), .n = {}, .e = {}};
  case Jwk::Kind::OctetKey:
    break;
  }
  return DecodingKey{.family = Family::Hmac, .bytes = std::move(*first), .n = {}, .e = {}};
}

// `KeyAlgorithm`'s Debug for the name a JWK's `alg` was read from.
std::string_view key_algorithm_debug(std::string_view name) {
  constexpr std::array<std::string_view, 13> kSame = {
      "HS256", "HS384", "HS512", "ES256", "ES384", "RS256",  "RS384",
      "RS512", "PS256", "PS384", "PS512", "EdDSA", "RSA1_5",
  };
  if (std::ranges::find(kSame, name) != kSame.end()) {
    return name;
  }
  if (name == "RSA-OAEP") {
    return "RSA_OAEP";
  }
  return name == "RSA-OAEP-256" ? "RSA_OAEP_256" : "UNKNOWN_ALGORITHM";
}

// `reqwest::get(url)`, `error_for_status` and `json` up to the bytes: the body, or the cause
// upstream reports (`fetch jwks <url>: ...` before the body, `parse jwks <url>: ...` while reading
// it).
boost::asio::awaitable<std::expected<std::string, std::string>> fetch(std::string url) {
  llm::http::Client client;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto response = co_await client.send({.method = "GET", .url = url, .headers = {}, .body = {}});
  if (!response) {
    co_return std::unexpected(std::format("fetch jwks {}: {}", url, to_string(response.error())));
  }
  const std::uint16_t status = response->status();
  if (status >= 400 && status < 600) {
    co_return std::unexpected(std::format("fetch jwks {}: {}", url,
                                          to_string(llm::http::HttpError{
                                              .kind = llm::http::HttpError::Kind::Status,
                                              .url = response->url(),
                                              .status = status,
                                          })));
  }
  std::string body;
  while (true) {
    auto chunk = co_await response->chunk();
    if (!chunk) {
      co_return std::unexpected(std::format("parse jwks {}: {}", url, to_string(chunk.error())));
    }
    if (!*chunk) {
      co_return body;
    }
    body += **chunk;
  }
}

} // namespace

void Verifier::set_legacy_secret(std::string secret) {
  legacy_hs256_ = DecodingKey{.family = Family::Hmac, .bytes = std::move(secret), .n = {}, .e = {}};
}

std::expected<void, std::optional<std::string>> Verifier::add_jwks(std::string_view document,
                                                                   std::string_view url) {
  const auto keys = core::json::from_slice(document, read_jwk_set, {.raw_value_key = false});
  if (!keys) {
    return std::unexpected(std::nullopt);
  }
  for (const Jwk& jwk : *keys) {
    if (!jwk.kid) {
      log::warn(kTarget, "jwks key missing kid, skipping");
      continue;
    }
    const std::string& kid = *jwk.kid;
    if (!jwk.alg) {
      log::warn(kTarget, std::format("jwks kid={} has no alg, skipping", kid));
      continue;
    }
    Algorithm alg = Algorithm::ES256;
    if (*jwk.alg == "RS256") {
      alg = Algorithm::RS256;
    } else if (*jwk.alg == "EdDSA") {
      alg = Algorithm::EdDSA;
    } else if (*jwk.alg != "ES256") {
      log::warn(kTarget, std::format("jwks kid={} has unsupported alg {}, skipping", kid,
                                     key_algorithm_debug(*jwk.alg)));
      continue;
    }
    auto key = from_jwk(jwk);
    if (!key) {
      return std::unexpected(
          std::format("decode jwk kid={}: Base64 error: {}", kid, to_string(key.error())));
    }
    asymmetric_.insert_or_assign(kid, AsymmetricKey{.alg = alg, .key = std::move(*key)});
  }
  log::info(kTarget,
            std::format("loaded {} asymmetric jwt key(s) from {}", asymmetric_.size(), url));
  return {};
}

std::expected<core::Uuid, AuthFailure> Verifier::verify(std::string_view token,
                                                        core::Timestamp now) const {
  // `decode_header`: the header is what comes before the last two dots.
  const std::size_t last = token.rfind('.');
  const std::string_view message = token.substr(0, last == std::string_view::npos ? 0 : last);
  const std::size_t second = message.rfind('.');
  if (last == std::string_view::npos || second == std::string_view::npos) {
    return std::unexpected(AuthFailure::Malformed);
  }
  const auto header_json = b64_decode(message.substr(0, second));
  if (!header_json) {
    return std::unexpected(AuthFailure::Malformed);
  }
  const auto header = core::json::from_slice(*header_json, read_header, {.raw_value_key = false});
  if (!header) {
    return std::unexpected(AuthFailure::Malformed);
  }

  const DecodingKey* key = nullptr;
  Algorithm alg = Algorithm::HS256;
  if (header->alg == Algorithm::HS256) {
    if (!legacy_hs256_) {
      return std::unexpected(AuthFailure::BadSignature);
    }
    key = &*legacy_hs256_;
  } else {
    if (!header->kid) {
      return std::unexpected(AuthFailure::Malformed);
    }
    const auto entry = asymmetric_.find(*header->kid);
    if (entry == asymmetric_.end()) {
      return std::unexpected(AuthFailure::BadSignature);
    }
    alg = entry->second.alg;
    key = &entry->second.key;
  }

  if (const auto failure =
          check_signature(header->alg, alg, *key, message, token.substr(last + 1))) {
    return std::unexpected(*failure);
  }
  const auto payload = b64_decode(message.substr(second + 1));
  if (!payload) {
    return std::unexpected(AuthFailure::Malformed);
  }
  const auto claims = core::json::from_slice(*payload, read_claims, {.raw_value_key = false});
  if (!claims) {
    return std::unexpected(AuthFailure::Malformed);
  }
  // jsonwebtoken refuses `exp < now - 60`, and upstream then `exp < now`.
  if (claims->exp && *claims->exp < now.timestamp()) {
    return std::unexpected(AuthFailure::Expired);
  }
  if (!claims->sub) {
    return std::unexpected(AuthFailure::MissingSub);
  }
  const auto user = core::Uuid::parse(*claims->sub);
  if (!user) {
    return std::unexpected(AuthFailure::Malformed);
  }
  return *user;
}

AuthSources auth_sources(const store::EnvLookup& env) {
  AuthSources sources;
  sources.jwks_url = config::var(env, "SUPABASE_JWKS_URL");
  if (!sources.jwks_url) {
    if (auto base = config::var(env, "SUPABASE_URL")) {
      while (base->ends_with('/')) {
        base->pop_back();
      }
      sources.jwks_url = *base + "/auth/v1/.well-known/jwks.json";
    }
  }
  sources.jwt_secret = config::var(env, "SUPABASE_JWT_SECRET");
  if (sources.jwt_secret && sources.jwt_secret->empty()) {
    sources.jwt_secret.reset();
  }
  return sources;
}

boost::asio::awaitable<std::expected<std::shared_ptr<const Verifier>, AnyhowError>>
build_verifier(AuthSources sources) {
  if (!sources.jwks_url && !sources.jwt_secret) {
    co_return std::unexpected(AnyhowError{
        .context = "no JWT validation source configured: set SUPABASE_URL (preferred) or "
                   "SUPABASE_JWKS_URL for asymmetric JWT validation, and/or SUPABASE_JWT_SECRET "
                   "for the legacy HS256 path",
        .causes = {},
    });
  }
  auto verifier = std::make_shared<Verifier>();
  if (sources.jwks_url) {
    const std::string url = *sources.jwks_url;
    const auto failed = [&url](std::string cause) {
      return std::unexpected(AnyhowError{
          .context = "failed to load Supabase JWKS from " + url,
          .causes = {std::move(cause)},
      });
    };
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    auto document = co_await fetch(url);
    if (!document) {
      co_return failed(std::move(document.error()));
    }
    auto added = verifier->add_jwks(*document, url);
    if (!added) {
      co_return failed(added.error().value_or(std::format(
          "parse jwks {}: {}", url,
          to_string(llm::http::HttpError{.kind = llm::http::HttpError::Kind::Decode}))));
    }
  }
  if (sources.jwt_secret) {
    verifier->set_legacy_secret(std::move(*sources.jwt_secret));
  }
  co_return verifier;
}

} // namespace eros::server::auth
