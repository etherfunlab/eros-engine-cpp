// SPDX-License-Identifier: MIT
// Upstream's `auth/supabase.rs` and `auth/middleware.rs` over jsonwebtoken 10.4.0 (`decoding.rs`,
// `validation.rs`, `jwk.rs`, `crypto/rust_crypto/`) and base64 0.22.1's decoder.
#include "anyhow.hpp"
#include "app_state.hpp"
#include "auth/jwt.hpp"
#include "auth/middleware.hpp"
#include "config/env.hpp"
#include "http/response.hpp"
#include "http/router.hpp"
#include "log.hpp"
#include "panic.hpp"
#include "routes/router.hpp"
#include "support/http_server.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/beast/http/verb.hpp>
#include <catch2/catch_test_macros.hpp>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rsa.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace http = eros::server::http;
using boost::beast::http::verb;
using eros::core::Timestamp;
using eros::core::Uuid;
using eros::server::AnyhowError;
using eros::server::auth::AuthFailure;
using eros::server::auth::AuthSources;
using eros::server::auth::Verifier;
using eros::server::testing::Client;
using eros::server::testing::TestServer;
using eros::server::testing::without_date;

constexpr std::string_view kSecret = "test-secret";
constexpr std::string_view kUser = "00000000-0000-0000-0000-000000000001";
constexpr std::int64_t kNow = 1'800'000'000;

// `DateTime::from_timestamp(secs, 0).unwrap()`.
Timestamp at(std::int64_t seconds) {
  const auto value = Timestamp::from_timestamp(seconds);
  if (!value) {
    throw std::logic_error("test instant out of range");
  }
  return *value;
}

std::string b64url(std::string_view bytes) {
  constexpr std::string_view kAlphabet =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string out;
  std::uint32_t buffer = 0;
  int bits = 0;
  for (const char c : bytes) {
    buffer = (buffer << 8U) | static_cast<unsigned char>(c);
    bits += 8;
    while (bits >= 6) {
      bits -= 6;
      out += kAlphabet[(buffer >> static_cast<unsigned>(bits)) & 0x3FU];
    }
  }
  if (bits > 0) {
    out += kAlphabet[(buffer << static_cast<unsigned>(6 - bits)) & 0x3FU];
  }
  return out;
}

std::string hmac_sha256(std::string_view key, std::string_view message) {
  std::array<unsigned char, EVP_MAX_MD_SIZE> out{};
  unsigned int length = 0;
  HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
       reinterpret_cast<const unsigned char*>(message.data()), message.size(), out.data(), &length);
  return {reinterpret_cast<const char*>(out.data()), length};
}

using Pkey = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;

Pkey generate(const char* type, const char* parameter = nullptr) {
  EVP_PKEY* key = nullptr;
  if (std::string_view{type} == "RSA") {
    key = EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", static_cast<std::size_t>(2048));
  } else if (parameter != nullptr) {
    key = EVP_PKEY_Q_keygen(nullptr, nullptr, type, parameter);
  } else {
    key = EVP_PKEY_Q_keygen(nullptr, nullptr, type);
  }
  if (key == nullptr) {
    throw std::runtime_error("keygen failed");
  }
  return {key, &EVP_PKEY_free};
}

// An RSA key of 2048 bits whose public exponent is `exponent`.
Pkey rsa_with_exponent(unsigned long exponent) {
  std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> ctx(
      EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr), &EVP_PKEY_CTX_free);
  std::unique_ptr<BIGNUM, decltype(&BN_free)> e(BN_new(), &BN_free);
  BN_set_word(e.get(), exponent);
  EVP_PKEY* key = nullptr;
  if (EVP_PKEY_keygen_init(ctx.get()) != 1 ||
      EVP_PKEY_CTX_set_rsa_keygen_bits(ctx.get(), 2048) != 1 ||
      EVP_PKEY_CTX_set1_rsa_keygen_pubexp(ctx.get(), e.get()) != 1 ||
      EVP_PKEY_generate(ctx.get(), &key) != 1) {
    throw std::runtime_error("keygen failed");
  }
  return {key, &EVP_PKEY_free};
}

// A signature over `message`: PKCS#1 v1.5 or ECDSA with SHA-256 when `md` is set, else Ed25519.
// ECDSA's DER is turned into the JWS form, `r || s` of 32 bytes each.
std::string sign(EVP_PKEY* key, const EVP_MD* md, std::string_view message) {
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
  std::size_t length = 0;
  const auto* data = reinterpret_cast<const unsigned char*>(message.data());
  if (EVP_DigestSignInit(ctx.get(), nullptr, md, nullptr, key) != 1 ||
      EVP_DigestSign(ctx.get(), nullptr, &length, data, message.size()) != 1) {
    throw std::runtime_error("sign init failed");
  }
  std::string out(length, '\0');
  if (EVP_DigestSign(ctx.get(), reinterpret_cast<unsigned char*>(out.data()), &length, data,
                     message.size()) != 1) {
    throw std::runtime_error("sign failed");
  }
  out.resize(length);
  if (EVP_PKEY_get_base_id(key) != EVP_PKEY_EC) {
    return out;
  }
  const auto* der = reinterpret_cast<const unsigned char*>(out.data());
  ECDSA_SIG* sig = d2i_ECDSA_SIG(nullptr, &der, static_cast<long>(out.size()));
  std::string raw(64, '\0');
  BN_bn2binpad(ECDSA_SIG_get0_r(sig), reinterpret_cast<unsigned char*>(raw.data()), 32);
  BN_bn2binpad(ECDSA_SIG_get0_s(sig), reinterpret_cast<unsigned char*>(raw.data() + 32), 32);
  ECDSA_SIG_free(sig);
  return raw;
}

std::string bn_param(EVP_PKEY* key, const char* name) {
  BIGNUM* bn = nullptr;
  EVP_PKEY_get_bn_param(key, name, &bn);
  std::string out(static_cast<std::size_t>(BN_num_bytes(bn)), '\0');
  BN_bn2bin(bn, reinterpret_cast<unsigned char*>(out.data()));
  BN_free(bn);
  return out;
}

// The JWK of a public key, with `extra` members appended.
std::string jwk(EVP_PKEY* key, std::string_view kid, std::string_view alg,
                std::string_view extra = "") {
  std::string members;
  switch (EVP_PKEY_get_base_id(key)) {
  case EVP_PKEY_RSA:
    members = std::format(R"("kty":"RSA","n":"{}","e":"{}")", b64url(bn_param(key, "n")),
                          b64url(bn_param(key, "e")));
    break;
  case EVP_PKEY_EC: {
    std::array<unsigned char, 65> point{};
    std::size_t length = 0;
    EVP_PKEY_get_octet_string_param(key, OSSL_PKEY_PARAM_PUB_KEY, point.data(), point.size(),
                                    &length);
    const std::string_view bytes(reinterpret_cast<const char*>(point.data()), length);
    members = std::format(R"("kty":"EC","crv":"P-256","x":"{}","y":"{}")",
                          b64url(bytes.substr(1, 32)), b64url(bytes.substr(33, 32)));
    break;
  }
  default: {
    std::array<unsigned char, 32> raw{};
    std::size_t length = raw.size();
    EVP_PKEY_get_raw_public_key(key, raw.data(), &length);
    members = std::format(R"("kty":"OKP","crv":"Ed25519","x":"{}")",
                          b64url({reinterpret_cast<const char*>(raw.data()), length}));
  }
  }
  return std::format(R"({{"kid":"{}","alg":"{}",{}{}}})", kid, alg, members, extra);
}

// `header.claims.signature`, each part base64url as given.
std::string token(std::string_view header, std::string_view claims,
                  const std::function<std::string(std::string_view)>& signer) {
  const std::string message = b64url(header) + "." + b64url(claims);
  return message + "." + b64url(signer(message));
}

std::string hs256(std::string_view claims,
                  std::string_view header = R"({"alg":"HS256","typ":"JWT"})",
                  std::string_view secret = kSecret) {
  return token(header, claims, [secret](std::string_view m) { return hmac_sha256(secret, m); });
}

std::string claims_until(std::int64_t exp, std::string_view sub = kUser) {
  return std::format(R"({{"sub":"{}","exp":{}}})", sub, exp);
}

Verifier legacy() {
  Verifier verifier;
  verifier.set_legacy_secret(std::string{kSecret});
  return verifier;
}

std::expected<std::shared_ptr<const Verifier>, AnyhowError> build(AuthSources sources) {
  asio::io_context io;
  std::optional<std::expected<std::shared_ptr<const Verifier>, AnyhowError>> out;
  asio::co_spawn(io, eros::server::auth::build_verifier(std::move(sources)),
                 [&](const std::exception_ptr& error,
                     std::expected<std::shared_ptr<const Verifier>, AnyhowError> result) {
                   if (error) {
                     std::rethrow_exception(error);
                   }
                   out = std::move(result);
                 });
  io.run();
  if (!out) {
    throw std::logic_error("build_verifier did not finish");
  }
  return std::move(*out);
}

eros::store::EnvLookup variables(std::map<std::string, std::string, std::less<>> values) {
  return [values = std::move(values)](std::string_view name) -> std::optional<std::string> {
    const auto found = values.find(name);
    if (found == values.end()) {
      return std::nullopt;
    }
    return found->second;
  };
}

// A router serving `document` at `/jwks`, and plain text at `/text`.
http::Router jwks_router(std::string document) {
  http::Router router;
  router.add(verb::get, "/jwks",
             [document = std::move(document)](http::Request) -> asio::awaitable<http::Response> {
               co_return http::json_response(200, document);
             });
  router.add(verb::get, "/text", [](http::Request) -> asio::awaitable<http::Response> {
    co_return http::text_response(200, "not json");
  });
  return router;
}

// The authenticated tree as `routes::router` will layer it, with one `POST /comp/echo` route that
// answers the user id it was given.
http::Router authenticated_router(std::vector<std::string> caller_secrets) {
  auto env = std::make_shared<eros::server::config::Env>();
  env->caller_secrets = std::move(caller_secrets);
  auto verifier = std::make_shared<Verifier>(legacy());
  const eros::server::AppState state{
      .config = env,
      .pool = {},
      .auth = verifier,
      .openrouter = nullptr,
      .embed = nullptr,
      .model_config = nullptr,
      .output_regex = nullptr,
      .stream_slots = nullptr,
      .byok = nullptr,
      .chat_queue_notify = nullptr,
      .world_configured = false,
      .stories_configured = false,
  };
  http::Router router;
  router.add(
      verb::post, "/comp/echo",
      [](http::Request request) -> asio::awaitable<http::Response> {
        co_return http::text_response(200, request.user ? request.user->to_string() : "none");
      },
      eros::server::routes::authenticated(state));
  return router;
}

std::string post(std::string_view headers, std::string_view method = "POST") {
  return std::format("{} /comp/echo HTTP/1.1\r\nhost: localhost\r\ncontent-length: 0\r\n{}\r\n",
                     method, headers);
}

constexpr std::string_view kBody = R"({"code":"caller_forbidden","message":"caller secret )"
                                   R"(missing or wrong","user_message":"请求无效"})";

constexpr std::string_view kUnauthorized =
    "HTTP/1.1 401 Unauthorized\r\ncontent-length: 0\r\ndate: <date>\r\n\r\n";

} // namespace

TEST_CASE("auth::hs256_valid_token_gives_sub") {
  const Verifier verifier = legacy();
  const auto user = verifier.verify(hs256(claims_until(kNow + 3600)), at(kNow));
  REQUIRE(user);
  CHECK(user->to_string() == kUser);
  // `Uuid::parse_str` takes the simple, braced and URN forms in either case.
  for (const std::string_view sub : {
           "00000000000000000000000000000001",
           "{00000000-0000-0000-0000-000000000001}",
           "urn:uuid:00000000-0000-0000-0000-000000000001",
       }) {
    const auto parsed = verifier.verify(hs256(claims_until(kNow + 3600, sub)), at(kNow));
    REQUIRE(parsed);
    CHECK(parsed->to_string() == kUser);
  }
  // Another secret's signature, or no legacy secret at all.
  CHECK(verifier.verify(hs256(claims_until(kNow + 3600), R"({"alg":"HS256"})", "WRONG"),
                        at(kNow)) == std::unexpected(AuthFailure::BadSignature));
  CHECK(Verifier{}.verify(hs256(claims_until(kNow + 3600)), at(kNow)) ==
        std::unexpected(AuthFailure::BadSignature));
}

TEST_CASE("auth::expired_is_401_empty") {
  const Verifier verifier = legacy();
  // jsonwebtoken's 60 s of leeway is undone by upstream's own `exp < now`: valid through `exp`.
  CHECK(verifier.verify(hs256(claims_until(kNow)), at(kNow)));
  CHECK(verifier.verify(hs256(claims_until(kNow - 1)), at(kNow)) ==
        std::unexpected(AuthFailure::Expired));
  CHECK(verifier.verify(hs256(claims_until(kNow - 61)), at(kNow)) ==
        std::unexpected(AuthFailure::Expired));

  const TestServer server(authenticated_router({}));
  Client client(server.port());
  const std::int64_t now = eros::core::utc_now().timestamp();
  client.send(post("authorization: Bearer " + hs256(claims_until(now - 120)) + "\r\n"));
  CHECK(without_date(client.read_head()) == kUnauthorized);
  client.send(post("authorization: Bearer " + hs256(claims_until(now + 3600)) + "\r\n"));
  CHECK(without_date(client.read_head()) ==
        "HTTP/1.1 200 OK\r\ncontent-type: text/plain; charset=utf-8\r\ncontent-length: 36\r\n"
        "date: <date>\r\n\r\n");
  CHECK(client.read(36) == kUser);
}

// Upstream empties `required_spec_claims`, so a token without `exp` never expires; an `exp` that is
// there must be an integer `i64` and `u64` both take.
TEST_CASE("auth::missing_exp_never_expires") {
  const Verifier verifier = legacy();
  CHECK(verifier.verify(hs256(std::format(R"({{"sub":"{}"}})", kUser)), at(kNow)));
  for (const std::string_view exp : {
           "null",
           "\"1900000000\"",
           "1900000000.0",
           "1.9e9",
           "-1",
           "-0",
           "9223372036854775808",
           "18446744073709551616",
           "true",
           "[]",
           "{}",
       }) {
    INFO(exp);
    CHECK(verifier.verify(hs256(std::format(R"({{"sub":"{}","exp":{}}})", kUser, exp)), at(kNow)) ==
          std::unexpected(AuthFailure::Malformed));
  }
  CHECK(verifier.verify(hs256(std::format(R"({{"sub":"{}","exp":9223372036854775807}})", kUser)),
                        at(kNow)));
}

TEST_CASE("auth::sub_not_uuid_is_401") {
  const Verifier verifier = legacy();
  CHECK(verifier.verify(hs256(claims_until(kNow + 60, "abc")), at(kNow)) ==
        std::unexpected(AuthFailure::Malformed));
  CHECK(verifier.verify(hs256(R"({"exp":1900000000})"), at(kNow)) ==
        std::unexpected(AuthFailure::MissingSub));
  CHECK(verifier.verify(hs256(R"({"sub":null,"exp":1900000000})"), at(kNow)) ==
        std::unexpected(AuthFailure::MissingSub));
  CHECK(verifier.verify(hs256(R"({"sub":1,"exp":1900000000})"), at(kNow)) ==
        std::unexpected(AuthFailure::Malformed));

  const TestServer server(authenticated_router({}));
  Client client(server.port());
  client.send(post("authorization: Bearer " + hs256(claims_until(4'000'000'000, "abc")) + "\r\n"));
  CHECK(without_date(client.read_head()) == kUnauthorized);
}

TEST_CASE("auth::audience_ignored") {
  const Verifier verifier = legacy();
  for (const std::string_view aud :
       {R"("authenticated")", R"("someone-else")", R"(["a","b"])", "5", "null", "{}"}) {
    INFO(aud);
    CHECK(verifier.verify(
        hs256(std::format(R"({{"aud":{},"sub":"{}","exp":1900000000}})", aud, kUser)), at(kNow)));
  }
}

TEST_CASE("auth::rs256_es256_eddsa_from_jwks") {
  std::ostringstream logged;
  std::ostringstream errors;
  eros::server::log::init(variables({}), logged, errors);

  const Pkey rsa = generate("RSA");
  const Pkey ec = generate("EC", "P-256");
  const Pkey ed = generate("ED25519");
  const std::string document =
      std::format(R"({{"keys":[{},{},{},{},{},{},{}]}})", jwk(rsa.get(), "rsa", "RS256"),
                  jwk(ec.get(), "ec", "ES256", R"(,"use":"sig","key_ops":["verify"],"ext":true)"),
                  jwk(ed.get(), "ed", "EdDSA"), R"({"kty":"oct","k":"c2VjcmV0"})",
                  R"({"kid":"hs","alg":"HS256","kty":"oct","k":"c2VjcmV0"})",
                  R"({"kid":"odd","alg":"something-new","kty":"oct","k":"c2VjcmV0"})",
                  R"({"kid":"none","kty":"oct","k":"c2VjcmV0"})");
  const TestServer jwks(jwks_router(document));
  const std::string url = std::format("http://127.0.0.1:{}/jwks", jwks.port());
  const auto built = build({.jwks_url = url, .jwt_secret = std::nullopt});
  REQUIRE(built);
  const Verifier& verifier = **built;
  const std::string target = " eros_engine_cpp::auth::supabase: ";
  CHECK(logged.str().contains(" WARN" + target + "jwks key missing kid, skipping\n"));
  CHECK(logged.str().contains(" WARN" + target +
                              "jwks kid=hs has unsupported alg HS256, skipping\n"));
  CHECK(logged.str().contains(" WARN" + target +
                              "jwks kid=odd has unsupported alg UNKNOWN_ALGORITHM, skipping\n"));
  CHECK(logged.str().contains(" WARN" + target + "jwks kid=none has no alg, skipping\n"));
  CHECK(logged.str().contains(
      std::format(" INFO{}loaded 3 asymmetric jwt key(s) from {}\n", target, url)));

  const std::string claims = claims_until(kNow + 60);
  const auto signer = [](EVP_PKEY* key, const EVP_MD* md) {
    return [key, md](std::string_view m) { return sign(key, md, m); };
  };
  const std::string rs =
      token(R"({"alg":"RS256","kid":"rsa","typ":"JWT"})", claims, signer(rsa.get(), EVP_sha256()));
  const std::string es =
      token(R"({"alg":"ES256","kid":"ec","typ":"JWT"})", claims, signer(ec.get(), EVP_sha256()));
  const std::string eddsa =
      token(R"({"alg":"EdDSA","kid":"ed"})", claims, signer(ed.get(), nullptr));
  for (const std::string& accepted : {rs, es, eddsa}) {
    const auto user = verifier.verify(accepted, at(kNow));
    REQUIRE(user);
    CHECK(user->to_string() == kUser);
  }

  // A token signed by a key the JWKS does not hold, or tampered with.
  const Pkey other = generate("EC", "P-256");
  CHECK(verifier.verify(
            token(R"({"alg":"ES256","kid":"ec"})", claims, signer(other.get(), EVP_sha256())),
            at(kNow)) == std::unexpected(AuthFailure::BadSignature));
  std::string tampered = rs;
  tampered.back() = tampered.back() == 'A' ? 'Q' : 'A';
  CHECK(verifier.verify(tampered, at(kNow)) == std::unexpected(AuthFailure::BadSignature));
  // An unknown kid, a skipped one, and no kid at all.
  CHECK(verifier.verify(
            token(R"({"alg":"ES256","kid":"nope"})", claims, signer(ec.get(), EVP_sha256())),
            at(kNow)) == std::unexpected(AuthFailure::BadSignature));
  CHECK(verifier.verify(token(R"({"alg":"HS512","kid":"hs"})", claims,
                              [](std::string_view m) { return hmac_sha256("secret", m); }),
                        at(kNow)) == std::unexpected(AuthFailure::BadSignature));
  CHECK(verifier.verify(token(R"({"alg":"ES256"})", claims, signer(ec.get(), EVP_sha256())),
                        at(kNow)) == std::unexpected(AuthFailure::Malformed));
  // The header's `alg` must be the key's own.
  CHECK(verifier.verify(
            token(R"({"alg":"ES256","kid":"rsa"})", claims, signer(rsa.get(), EVP_sha256())),
            at(kNow)) == std::unexpected(AuthFailure::Malformed));
  CHECK(verifier.verify(
            token(R"({"alg":"RS384","kid":"rsa"})", claims, signer(rsa.get(), EVP_sha384())),
            at(kNow)) == std::unexpected(AuthFailure::Malformed));
  // No legacy secret: an HS256 token has no key.
  CHECK(verifier.verify(hs256(claims), at(kNow)) == std::unexpected(AuthFailure::BadSignature));
  // The claims are checked as for HS256.
  CHECK(verifier.verify(token(R"({"alg":"EdDSA","kid":"ed"})", claims_until(kNow - 1),
                              signer(ed.get(), nullptr)),
                        at(kNow)) == std::unexpected(AuthFailure::Expired));
}

// The checks jsonwebtoken's `rust_crypto` verifiers make of a key before OpenSSL sees it, and its
// handling of what `from_jwk` gave it.
TEST_CASE("auth::jwks_keys_checked_as_rustcrypto") {
  std::ostringstream logged;
  std::ostringstream errors;
  eros::server::log::init(variables({}), logged, errors);

  // rsa 0.9.10 takes a public exponent up to 2^33 - 1; OpenSSL would take more.
  const Pkey largest = rsa_with_exponent((1UL << 33U) - 1);
  const Pkey too_large = rsa_with_exponent((1UL << 33U) + 1);
  const Pkey ed = generate("ED25519");
  std::array<unsigned char, 32> raw{};
  std::size_t raw_length = raw.size();
  EVP_PKEY_get_raw_public_key(ed.get(), raw.data(), &raw_length);
  const std::string ed_x(reinterpret_cast<const char*>(raw.data()), raw_length);
  const Pkey ec = generate("EC", "P-256");
  const std::string document = std::format(
      R"({{"keys":[{},{},{},{},{},{},{},{}]}})", jwk(largest.get(), "largest", "RS256"),
      jwk(too_large.get(), "too-large", "RS256"),
      // A key whose x has a byte more than 32: its first 32 are the key.
      std::format(R"({{"kid":"long","alg":"EdDSA","kty":"OKP","crv":"Ed25519","x":"{}"}})",
                  b64url(ed_x + '\x01')),
      std::format(R"({{"kid":"short","alg":"EdDSA","kty":"OKP","crv":"Ed25519","x":"{}"}})",
                  b64url(ed_x.substr(1))),
      // A point that is not on the curve, and a key of the wrong family for its `alg`.
      std::format(R"({{"kid":"off","alg":"ES256","kty":"EC","crv":"P-256","x":"{}","y":"{}"}})",
                  b64url(std::string(32, '\x01')), b64url(std::string(32, '\x02'))),
      R"({"kid":"oct","alg":"ES256","kty":"oct","k":"c2VjcmV0"})",
      // The same kid twice: the later key is kept.
      R"({"kid":"twice","alg":"ES256","kty":"oct","k":"c2VjcmV0"})",
      jwk(ec.get(), "twice", "ES256"));
  Verifier verifier;
  REQUIRE(verifier.add_jwks(document, "u"));
  CHECK(logged.str().contains("loaded 7 asymmetric jwt key(s) from u\n"));

  const std::string claims = claims_until(kNow + 60);
  const auto signed_by = [&](std::string_view header, EVP_PKEY* key, const EVP_MD* md) {
    return verifier.verify(
        token(header, claims, [key, md](std::string_view m) { return sign(key, md, m); }),
        at(kNow));
  };
  CHECK(signed_by(R"({"alg":"RS256","kid":"largest"})", largest.get(), EVP_sha256()));
  CHECK(signed_by(R"({"alg":"RS256","kid":"too-large"})", too_large.get(), EVP_sha256()) ==
        std::unexpected(AuthFailure::BadSignature));
  CHECK(signed_by(R"({"alg":"EdDSA","kid":"long"})", ed.get(), nullptr));
  CHECK_THROWS_AS(std::ignore = signed_by(R"({"alg":"EdDSA","kid":"short"})", ed.get(), nullptr),
                  eros::server::RustPanic);
  CHECK(signed_by(R"({"alg":"ES256","kid":"off"})", ec.get(), EVP_sha256()) ==
        std::unexpected(AuthFailure::Malformed));
  CHECK(signed_by(R"({"alg":"ES256","kid":"oct"})", ec.get(), EVP_sha256()) ==
        std::unexpected(AuthFailure::Malformed));
  CHECK(signed_by(R"({"alg":"ES256","kid":"twice"})", ec.get(), EVP_sha256()));
}

TEST_CASE("auth::caller_secret_gate_runs_first_with_403_body") {
  const std::string secret(40, 'k');
  const TestServer server(authenticated_router({secret}));
  Client client(server.port());
  const std::string bearer = "authorization: Bearer " + hs256(claims_until(4'000'000'000)) + "\r\n";
  const std::string forbidden =
      std::format("HTTP/1.1 403 Forbidden\r\ncontent-type: application/json\r\ncontent-length: "
                  "{}\r\ndate: <date>\r\n\r\n",
                  kBody.size());

  // Neither header: the gate answers before the token is looked at.
  for (const std::string& headers : {
           std::string{},
           bearer,
           std::format("{}x-caller-secret: {}x\r\n", bearer, secret),
           std::format("{}x-caller-secret: {}\r\n", bearer, secret.substr(1)),
       }) {
    client.send(post(headers));
    CHECK(without_date(client.read_head()) == forbidden);
    CHECK(client.read(kBody.size()) == kBody);
  }
  client.send(post("x-caller-secret: " + secret + "\r\n"));
  CHECK(without_date(client.read_head()) == kUnauthorized);
  client.send(post("x-caller-secret: " + secret + "\r\n" + bearer));
  CHECK(without_date(client.read_head()).starts_with("HTTP/1.1 200 OK\r\n"));
  CHECK(client.read(36) == kUser);
}

TEST_CASE("auth::wrong_method_without_token_is_401_with_allow") {
  const TestServer server(authenticated_router({}));
  Client client(server.port());
  client.send(post("", "GET"));
  CHECK(without_date(client.read_head()) ==
        "HTTP/1.1 401 Unauthorized\r\nallow: POST\r\ncontent-length: 0\r\ndate: <date>\r\n\r\n");
  client.send(post("authorization: Bearer " + hs256(claims_until(4'000'000'000)) + "\r\n", "GET"));
  CHECK(without_date(client.read_head()) ==
        "HTTP/1.1 405 Method Not Allowed\r\nallow: POST\r\ncontent-length: 0\r\ndate: "
        "<date>\r\n\r\n");

  const std::string secret(32, 's');
  const TestServer gated(authenticated_router({secret}));
  Client gated_client(gated.port());
  gated_client.send(post("", "DELETE"));
  // axum's `RouteFuture` adds `allow` to the layer's answer, after its own headers.
  CHECK(without_date(gated_client.read_head()) ==
        std::format("HTTP/1.1 403 Forbidden\r\ncontent-type: application/json\r\nallow: POST\r\n"
                    "content-length: {}\r\ndate: <date>\r\n\r\n",
                    kBody.size()));
  CHECK(gated_client.read(kBody.size()) == kBody);
}

// `Authorization` must be visible ASCII and start with exactly `Bearer `.
TEST_CASE("auth::bearer_header_must_be_exact") {
  const TestServer server(authenticated_router({}));
  Client client(server.port());
  const std::string jwt = hs256(claims_until(4'000'000'000));
  for (const std::string& header : {
           "authorization: bearer " + jwt,
           "authorization: Bearer  " + jwt,
           "authorization: Bearer\t" + jwt,
           "authorization: Token " + jwt,
           "authorization: Bearer " + jwt + "\xc3\xa9",
           std::string{"authorization: Bearer "},
           "x-authorization: Bearer " + jwt,
       }) {
    INFO(header);
    client.send(post(header + "\r\n"));
    CHECK(without_date(client.read_head()) == kUnauthorized);
  }
  // The first `Authorization` counts.
  client.send(post("authorization: Bearer " + jwt + "\r\nauthorization: x\r\n"));
  CHECK(without_date(client.read_head()).starts_with("HTTP/1.1 200 OK\r\n"));
  CHECK(client.read(36) == kUser);
}

// The header and claims are read as serde reads jsonwebtoken's `Header`, upstream's `Claims` and
// jsonwebtoken's `ClaimsForValidation`, all from the same bytes.
TEST_CASE("auth::header_and_claims_decode_as_serde") {
  const Verifier verifier = legacy();
  const auto verdict = [&](std::string_view claims,
                           std::string_view header = R"({"alg":"HS256"})") {
    return verifier.verify(hs256(claims, header), at(kNow));
  };
  const std::string sub = std::format(R"("sub":"{}")", kUser);
  // A duplicate field of either struct.
  CHECK_FALSE(verdict(std::format(R"({{{},{}}})", sub, sub)));
  CHECK_FALSE(verdict(std::format(R"({{{},"exp":1900000000,"exp":1900000000}})", sub)));
  CHECK_FALSE(verdict(std::format(R"({{{},"iss":"a","iss":"a"}})", sub)));
  CHECK_FALSE(verdict(std::format(R"({{{},"aud":"a","aud":"a"}})", sub)));
  CHECK_FALSE(verdict(std::format(R"({{{},"nbf":1,"nbf":1}})", sub)));
  CHECK(verdict(std::format(R"({{{},"other":1,"other":"x"}})", sub)));
  // A struct read from a sequence: never both.
  CHECK_FALSE(verdict(std::format(R"(["{}",1900000000])", kUser)));
  // `nbf` is not checked, but `ClaimsForValidation` loses its place after a non-empty container.
  for (const std::string_view nbf : {"1", "-1", "\"x\"", "null", "{}", "[ ]", "1e400"}) {
    INFO(nbf);
    CHECK(verdict(std::format(R"({{{},"nbf":{}}})", sub, nbf)));
  }
  CHECK(verdict(std::format(R"({{{},"nbf":4000000000}})", sub)));
  for (const std::string_view nbf : {"[1]", R"({"a":1})"}) {
    INFO(nbf);
    CHECK_FALSE(verdict(std::format(R"({{{},"nbf":{}}})", sub, nbf)));
  }
  // `iss` and `aud` are buffered and then dropped: a value that cannot be buffered still reads
  // past cleanly unless the failure leaves the reader inside a container that goes on.
  for (const std::string_view iss : {"1e400", "[1e400]", R"({"a":[1e400]})", R"("\ud800")"}) {
    INFO(iss);
    CHECK(verdict(std::format(R"({{{},"iss":{}}})", sub, iss)));
  }
  for (const std::string_view iss : {"[1e400,1]", R"("\udc00")", R"("\ud800x")"}) {
    INFO(iss);
    CHECK_FALSE(verdict(std::format(R"({{{},"iss":{}}})", sub, iss)));
  }
  // Trailing text, and syntax serde_json refuses anywhere.
  CHECK_FALSE(verdict(std::format(R"({{{}}} )", sub) + "x"));
  CHECK_FALSE(verdict(std::format(R"({{{},"other":[1,]}})", sub)));

  // The header: `alg` required, as a variant name or a map of one; extra members only strings.
  const std::string claims = std::format("{{{}}}", sub);
  CHECK(verdict(claims, R"({"alg":{"HS256":null}})"));
  CHECK(
      verdict(claims, R"({"alg":"HS256","typ":null,"kid":null,"cty":"x","x5c":["a"],"crit":[]})"));
  CHECK(verdict(claims, R"({"alg":"HS256","custom":"x","custom":"y"})"));
  for (const std::string_view header : {
           R"({"typ":"JWT"})",
           R"({"alg":"hs256"})",
           R"({"alg":"HS256","alg":"HS256"})",
           R"({"alg":"HS256","custom":1})",
           R"({"alg":"HS256","kid":5})",
           R"({"alg":"HS256","x5c":[1]})",
           R"(["HS256"])",
           R"({"alg":"none"})",
           R"({"alg":"HS256","jwk":{"kty":"EC"}})",
       }) {
    INFO(header);
    CHECK(verdict(claims, header) == std::unexpected(AuthFailure::Malformed));
  }
  CHECK(verdict(claims, R"({"alg":"HS256","jwk":{"kty":"oct","k":"AA","kid":"x"}})"));

  // Exactly three parts, each strict unpadded base64url.
  const std::string good = hs256(claims);
  CHECK_FALSE(verifier.verify(good + ".", at(kNow)));
  CHECK_FALSE(verifier.verify(good.substr(0, good.rfind('.')), at(kNow)));
  CHECK_FALSE(verifier.verify(good + "=", at(kNow)));
  CHECK_FALSE(verifier.verify("", at(kNow)));
}

TEST_CASE("auth::boot_sources_and_errors") {
  std::ostringstream logged;
  std::ostringstream errors;
  eros::server::log::init(variables({}), logged, errors);

  const auto sources = [](std::map<std::string, std::string, std::less<>> values) {
    return eros::server::auth::auth_sources(variables(std::move(values)));
  };
  CHECK(sources({{"SUPABASE_URL", "https://x.example//"}}).jwks_url ==
        "https://x.example/auth/v1/.well-known/jwks.json");
  CHECK(sources({{"SUPABASE_URL", "https://x.example"}, {"SUPABASE_JWKS_URL", "http://k/j"}})
            .jwks_url == "http://k/j");
  CHECK(sources({{"SUPABASE_JWT_SECRET", ""}}).jwt_secret == std::nullopt);
  CHECK(sources({{"SUPABASE_JWT_SECRET", "s"}}).jwt_secret == "s");

  const auto none = build({});
  REQUIRE_FALSE(none);
  CHECK(none.error() ==
        AnyhowError{.context = "no JWT validation source configured: set SUPABASE_URL (preferred) "
                               "or SUPABASE_JWKS_URL for asymmetric JWT validation, and/or "
                               "SUPABASE_JWT_SECRET for the legacy HS256 path",
                    .causes = {}});

  const auto refused = [](const std::string& url) {
    const auto built = build({.jwks_url = url, .jwt_secret = "s"});
    REQUIRE_FALSE(built);
    CHECK(built.error().context == "failed to load Supabase JWKS from " + url);
    REQUIRE(built.error().causes.size() == 1);
    return built.error().causes[0];
  };
  const TestServer server(jwks_router(
      R"({"keys":[{"kid":"a","alg":"ES256","kty":"EC","crv":"P-256","x":"!AAA","y":"AA"}]})"));
  const std::string base = std::format("http://127.0.0.1:{}", server.port());
  CHECK(refused(base + "/missing") == std::format("fetch jwks {0}/missing: HTTP status client "
                                                  "error (404 Not Found) for url ({0}/missing)",
                                                  base));
  CHECK(refused(base + "/text") ==
        std::format("parse jwks {}/text: error decoding response body", base));
  CHECK(refused(base + "/jwks") == "decode jwk kid=a: Base64 error: Invalid symbol 33, offset 0.");
  CHECK(refused("not a url") == "fetch jwks not a url: builder error");

  // The legacy secret alone needs no fetch.
  const auto legacy_only = build({.jwks_url = std::nullopt, .jwt_secret = std::string{kSecret}});
  REQUIRE(legacy_only);
  CHECK((*legacy_only)->verify(hs256(claims_until(kNow)), at(kNow)));
}

// base64 0.22.1's `URL_SAFE_NO_PAD` decoder and the Display of its errors, through a JWK.
TEST_CASE("auth::jwk_base64_errors_are_base64s") {
  std::ostringstream logged;
  std::ostringstream errors;
  eros::server::log::init(variables({}), logged, errors);
  const auto refusal = [](std::string_view x) {
    Verifier verifier;
    const auto added = verifier.add_jwks(
        std::format(
            R"({{"keys":[{{"kid":"k","alg":"EdDSA","kty":"OKP","crv":"Ed25519","x":"{}"}}]}})", x),
        "u");
    REQUIRE_FALSE(added);
    REQUIRE(added.error());
    return *added.error();
  };
  CHECK(refusal("!AAA") == "decode jwk kid=k: Base64 error: Invalid symbol 33, offset 0.");
  CHECK(refusal("AB") == "decode jwk kid=k: Base64 error: Invalid last symbol 66, offset 1.");
  CHECK(refusal("AA==") == "decode jwk kid=k: Base64 error: Invalid padding");
  CHECK(refusal("AAAAA") == "decode jwk kid=k: Base64 error: Invalid input length: 5");
  CHECK(refusal("AAAA+AAA") == "decode jwk kid=k: Base64 error: Invalid symbol 43, offset 4.");
  CHECK(refusal("A=AA") == "decode jwk kid=k: Base64 error: Invalid symbol 61, offset 1.");

  // A document serde refuses: no `keys`, a JWK that is no key type, a duplicate member.
  for (const std::string_view document : {
           R"({})",
           R"({"keys":[{"kid":"k","kty":"EC","x":"AA"}]})",
           R"({"keys":[{"kid":"k","kid":"k","kty":"oct","k":"AA"}]})",
           R"({"keys":[{"kty":"oct","k":"AA","k":"AA"}]})",
           R"({"keys":{}})",
       }) {
    INFO(document);
    Verifier verifier;
    const auto added = verifier.add_jwks(document, "u");
    REQUIRE_FALSE(added);
    CHECK_FALSE(added.error());
  }
  Verifier verifier;
  CHECK(verifier.add_jwks(R"([[{"kty":"oct","k":"AA","extra":[1]}]])", "u"));
}
