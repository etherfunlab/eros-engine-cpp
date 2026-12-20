// SPDX-License-Identifier: MIT
// sqlx-postgres 0.8.6's `types/*.rs` for the types the store binds and reads: their binary
// encodings, `Type::compatible`, and the text of each decode error.

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/rust_format.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/query.hpp"
#include "types_internal.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace eros::store {

namespace {

using detail::TypeInfo;

constexpr Oid TEXT = 25;
constexpr Oid NAME = 19;
constexpr Oid BPCHAR = 1042;
constexpr Oid VARCHAR = 1043;
constexpr Oid UNKNOWN = 705;
constexpr Oid JSON = 114;
constexpr Oid JSONB = 3802;
constexpr Oid UUID = 2950;

// A type of `PgType::try_from_oid`: its OID, `display_name()`, and its element when `kind()` is
// `Array`.
struct Builtin {
  constexpr Builtin(Oid oid, std::string_view name, Oid element)
      : oid(oid), name(name), element(element) {}

  Oid oid;
  std::string_view name;
  Oid element;
};

constexpr std::array BUILTINS{
    Builtin{16, "BOOL", 0},
    Builtin{17, "BYTEA", 0},
    Builtin{18, "\"CHAR\"", 0},
    Builtin{19, "NAME", 0},
    Builtin{20, "INT8", 0},
    Builtin{21, "INT2", 0},
    Builtin{23, "INT4", 0},
    Builtin{25, "TEXT", 0},
    Builtin{26, "OID", 0},
    Builtin{114, "JSON", 0},
    Builtin{199, "JSON[]", 114},
    Builtin{600, "POINT", 0},
    Builtin{601, "LSEG", 0},
    Builtin{602, "PATH", 0},
    Builtin{603, "BOX", 0},
    Builtin{604, "POLYGON", 0},
    Builtin{628, "LINE", 0},
    Builtin{629, "LINE[]", 628},
    Builtin{650, "CIDR", 0},
    Builtin{651, "CIDR[]", 650},
    Builtin{700, "FLOAT4", 0},
    Builtin{701, "FLOAT8", 0},
    Builtin{705, "UNKNOWN", 0},
    Builtin{718, "CIRCLE", 0},
    Builtin{719, "CIRCLE[]", 718},
    Builtin{774, "MACADDR8", 0},
    Builtin{775, "MACADDR8[]", 774},
    Builtin{790, "MONEY", 0},
    Builtin{791, "MONEY[]", 790},
    Builtin{829, "MACADDR", 0},
    Builtin{869, "INET", 0},
    Builtin{1000, "BOOL[]", 16},
    Builtin{1001, "BYTEA[]", 17},
    Builtin{1002, "\"CHAR\"[]", 18},
    Builtin{1003, "NAME[]", 19},
    Builtin{1005, "INT2[]", 21},
    Builtin{1007, "INT4[]", 23},
    Builtin{1009, "TEXT[]", 25},
    Builtin{1014, "CHAR[]", 1042},
    Builtin{1015, "VARCHAR[]", 1043},
    Builtin{1016, "INT8[]", 20},
    Builtin{1017, "POINT[]", 600},
    Builtin{1018, "LSEG[]", 601},
    Builtin{1019, "PATH[]", 602},
    Builtin{1020, "BOX[]", 603},
    Builtin{1021, "FLOAT4[]", 700},
    Builtin{1022, "FLOAT8[]", 701},
    Builtin{1027, "POLYGON[]", 604},
    Builtin{1028, "OID[]", 26},
    Builtin{1040, "MACADDR[]", 829},
    Builtin{1041, "INET[]", 869},
    Builtin{1042, "CHAR", 0},
    Builtin{1043, "VARCHAR", 0},
    Builtin{1082, "DATE", 0},
    Builtin{1083, "TIME", 0},
    Builtin{1114, "TIMESTAMP", 0},
    Builtin{1115, "TIMESTAMP[]", 1114},
    Builtin{1182, "DATE[]", 1082},
    Builtin{1183, "TIME[]", 1083},
    Builtin{1184, "TIMESTAMPTZ", 0},
    Builtin{1185, "TIMESTAMPTZ[]", 1184},
    Builtin{1186, "INTERVAL", 0},
    Builtin{1187, "INTERVAL[]", 1186},
    Builtin{1231, "NUMERIC[]", 1700},
    Builtin{1266, "TIMETZ", 0},
    Builtin{1270, "TIMETZ[]", 1266},
    Builtin{1560, "BIT", 0},
    Builtin{1561, "BIT[]", 1560},
    Builtin{1562, "VARBIT", 0},
    Builtin{1563, "VARBIT[]", 1562},
    Builtin{1700, "NUMERIC", 0},
    Builtin{2249, "RECORD", 0},
    Builtin{2278, "VOID", 0},
    Builtin{2287, "RECORD[]", 2249},
    Builtin{2950, "UUID", 0},
    Builtin{2951, "UUID[]", 2950},
    Builtin{3802, "JSONB", 0},
    Builtin{3807, "JSONB[]", 3802},
    Builtin{3904, "INT4RANGE", 0},
    Builtin{3905, "INT4RANGE[]", 3904},
    Builtin{3906, "NUMRANGE", 0},
    Builtin{3907, "NUMRANGE[]", 3906},
    Builtin{3908, "TSRANGE", 0},
    Builtin{3909, "TSRANGE[]", 3908},
    Builtin{3910, "TSTZRANGE", 0},
    Builtin{3911, "TSTZRANGE[]", 3910},
    Builtin{3912, "DATERANGE", 0},
    Builtin{3913, "DATERANGE[]", 3912},
    Builtin{3926, "INT8RANGE", 0},
    Builtin{3927, "INT8RANGE[]", 3926},
    Builtin{4072, "JSONPATH", 0},
    Builtin{4073, "JSONPATH[]", 4072},
};

using TypeTable = std::unordered_map<Oid, std::shared_ptr<const TypeInfo>>;

const TypeTable& builtins() {
  static const TypeTable table = [] {
    TypeTable types;
    // An element is never an array itself, so elements are all in place before the arrays.
    for (const Builtin& type : BUILTINS) {
      if (type.element == 0) {
        types.emplace(type.oid, std::make_shared<const TypeInfo>(TypeInfo{
                                    .oid = type.oid,
                                    .name = std::string(type.name),
                                    .element = nullptr,
                                }));
      }
    }
    for (const Builtin& type : BUILTINS) {
      if (type.element != 0) {
        types.emplace(type.oid, std::make_shared<const TypeInfo>(TypeInfo{
                                    .oid = type.oid,
                                    .name = std::string(type.name),
                                    .element = types.at(type.element),
                                }));
      }
    }
    return types;
  }();
  return table;
}

// `name_eq`: type names equal under Postgres' rules for identifiers, a quoted part case-sensitive.
bool name_eq(std::string_view name1, std::string_view name2) {
  if (name1.starts_with("U&")) {
    return name1 == name2;
  }
  struct IdentifierChar {
    char32_t ch;
    bool case_sensitive;
  };
  const auto identifier_chars = [](std::string_view ident) {
    std::vector<IdentifierChar> chars;
    bool case_sensitive = false;
    bool last_char_quote = false;
    for (std::size_t pos = 0; pos < ident.size();) {
      const char32_t ch = core::next_char(ident, pos);
      if (ch == U'"') {
        if (!last_char_quote) {
          last_char_quote = true;
          continue;
        }
        last_char_quote = false;
      } else if (last_char_quote) {
        last_char_quote = false;
        case_sensitive = !case_sensitive;
      }
      chars.push_back(IdentifierChar{.ch = ch, .case_sensitive = case_sensitive});
    }
    return chars;
  };
  const auto lower = [](char32_t ch) {
    return ch >= U'A' && ch <= U'Z' ? static_cast<char32_t>(ch + (U'a' - U'A')) : ch;
  };
  const std::vector<IdentifierChar> chars1 = identifier_chars(name1);
  const std::vector<IdentifierChar> chars2 = identifier_chars(name2);
  if (chars1.size() != chars2.size()) {
    return false;
  }
  for (std::size_t i = 0; i < chars1.size(); ++i) {
    const IdentifierChar a = chars1[i];
    const IdentifierChar b = chars2[i];
    const bool equal =
        a.case_sensitive || b.case_sensitive ? a.ch == b.ch : lower(a.ch) == lower(b.ch);
    if (!equal) {
      return false;
    }
  }
  return true;
}

template <class U> void put_be(std::string& out, U value) {
  for (int shift = (static_cast<int>(sizeof(U)) - 1) * 8; shift >= 0; shift -= 8) {
    out.push_back(static_cast<char>(
        (static_cast<std::uint64_t>(value) >> static_cast<unsigned>(shift)) & 0xFFU));
  }
}

// byteorder's `BigEndian::read_uint`: the first `size` bytes of `bytes`, most significant first.
std::uint64_t read_be(std::string_view bytes, std::size_t size) {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < size; ++i) {
    value = (value << 8U) | static_cast<std::uint8_t>(bytes[i]);
  }
  return value;
}

// Where Rust panics reading a value shorter than its type: a slice indexed past its end.
void require_size(std::string_view bytes, std::size_t size) {
  if (bytes.size() < size) {
    throw std::out_of_range(
        std::format("range end index {} out of range for slice of length {}", size, bytes.size()));
  }
}

// `int_decode`: a big-endian integer of 1 to 8 bytes, sign-extended.
std::expected<std::int64_t, std::string> int_decode(std::string_view bytes) {
  if (bytes.empty()) {
    return std::unexpected("Value Buffer found empty while decoding to integer type");
  }
  if (bytes.size() > 8) {
    return std::unexpected(std::format(
        "Value Buffer exceeds 8 bytes while decoding to integer type. Buffer size = {} bytes ",
        bytes.size()));
  }
  const auto bits = static_cast<unsigned>(bytes.size() * 8);
  std::uint64_t value = read_be(bytes, bytes.size());
  if (bits < 64 && (value >> (bits - 1)) != 0) {
    value |= ~std::uint64_t{0} << bits;
  }
  return static_cast<std::int64_t>(value);
}

// `int_decode(value)?.try_into()`.
template <class I> std::expected<I, std::string> narrow_int(std::string_view bytes) {
  const auto value = int_decode(bytes);
  if (!value) {
    return std::unexpected(value.error());
  }
  if (*value < std::numeric_limits<I>::min() || *value > std::numeric_limits<I>::max()) {
    return std::unexpected("out of range integral type conversion attempted");
  }
  return static_cast<I>(*value);
}

// `std::str::from_utf8`'s error, `Utf8Error`'s Display text; none for valid UTF-8.
std::optional<std::string> utf8_error(std::string_view text) {
  const auto byte = [&text](std::size_t at) { return static_cast<std::uint8_t>(text[at]); };
  const auto continuation = [](std::uint8_t b) { return (b & 0xC0U) == 0x80U; };
  const auto invalid = [](std::size_t at, std::size_t length) {
    return std::format("invalid utf-8 sequence of {} bytes from index {}", length, at);
  };
  const auto incomplete = [](std::size_t at) {
    return std::format("incomplete utf-8 byte sequence from index {}", at);
  };
  std::size_t at = 0;
  while (at < text.size()) {
    const std::uint8_t first = byte(at);
    if (first < 0x80U) {
      ++at;
      continue;
    }
    std::size_t width = 0;
    std::uint8_t low = 0x80U;
    std::uint8_t high = 0xBFU;
    if (first >= 0xC2U && first <= 0xDFU) {
      width = 2;
    } else if (first >= 0xE0U && first <= 0xEFU) {
      width = 3;
      low = first == 0xE0U ? 0xA0U : 0x80U;
      high = first == 0xEDU ? 0x9FU : 0xBFU;
    } else if (first >= 0xF0U && first <= 0xF4U) {
      width = 4;
      low = first == 0xF0U ? 0x90U : 0x80U;
      high = first == 0xF4U ? 0x8FU : 0xBFU;
    } else {
      return invalid(at, 1);
    }
    for (std::size_t i = 1; i < width; ++i) {
      if (at + i >= text.size()) {
        return incomplete(at);
      }
      const std::uint8_t next = byte(at + i);
      const bool fits = i == 1 ? next >= low && next <= high : continuation(next);
      if (!fits) {
        return invalid(at, i);
      }
    }
    at += width;
  }
  return std::nullopt;
}

// 2000-01-01, in days after the Unix epoch.
constexpr std::int32_t POSTGRES_EPOCH_DAYS = 10957;

// 2000-01-01T00:00:00Z.
core::Timestamp postgres_epoch() {
  return core::Timestamp{} + core::Duration::days(POSTGRES_EPOCH_DAYS);
}

// `Vec<T>::decode` in binary: a one-dimensional array starting at 1, its elements read by
// `element`.
template <class T, class Element>
std::expected<std::vector<T>, std::string> decode_array(std::string_view bytes,
                                                        const TypeInfo& type, Element element) {
  const auto get_i32 = [&bytes] {
    require_size(bytes, 4);
    const auto value = static_cast<std::int32_t>(static_cast<std::uint32_t>(read_be(bytes, 4)));
    bytes.remove_prefix(4);
    return value;
  };
  const std::int32_t ndim = get_i32();
  if (ndim == 0) {
    return std::vector<T>{};
  }
  if (ndim != 1) {
    return std::unexpected(std::format(
        "encountered an array of {} dimensions; only one-dimensional arrays are supported", ndim));
  }
  get_i32(); // flags
  const auto element_oid = static_cast<Oid>(get_i32());
  if (detail::builtin_type(element_oid) == nullptr && type.element == nullptr) {
    return std::unexpected(
        std::format("failed to resolve array element type for oid {}", element_oid));
  }
  const std::int32_t len = get_i32();
  if (len < 0) {
    return std::unexpected(std::format("overflow converting array len ({}) to usize", len));
  }
  const std::int32_t lower = get_i32();
  if (lower != 1) {
    return std::unexpected(std::format("encountered an array with a lower bound of {} in the "
                                       "first dimension; only arrays starting at one are supported",
                                       lower));
  }
  std::vector<T> elements;
  elements.reserve(static_cast<std::size_t>(len));
  for (std::int32_t i = 0; i < len; ++i) {
    const std::int32_t element_len = get_i32();
    if (element_len == -1) {
      return std::unexpected(std::string(detail::UNEXPECTED_NULL));
    }
    if (element_len < 0) {
      return std::unexpected(
          std::format("overflow converting element_len ({}) to usize", element_len));
    }
    const auto size = static_cast<std::size_t>(element_len);
    require_size(bytes, size);
    auto value = element(bytes.substr(0, size));
    if (!value) {
      return std::unexpected(std::move(value.error()));
    }
    bytes.remove_prefix(size);
    elements.push_back(std::move(*value));
  }
  return elements;
}

// `&[T]::encode`: a one-dimensional array of `element_oid` starting at 1, each element written by
// `element` after its length.
template <class T, class Element>
std::expected<void, std::string> encode_array(const std::vector<T>& values, Oid element_oid,
                                              std::string& out, Element element) {
  if (values.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
    return std::unexpected(
        std::format("encoded array length is too large for Postgres: {}", values.size()));
  }
  put_be<std::uint32_t>(out, 1); // dimensions
  put_be<std::uint32_t>(out, 0); // flags
  put_be<std::uint32_t>(out, element_oid);
  put_be<std::uint32_t>(out, static_cast<std::uint32_t>(values.size()));
  put_be<std::uint32_t>(out, 1); // lower bound
  for (const T& value : values) {
    const std::size_t at = out.size();
    put_be<std::uint32_t>(out, 0);
    element(value, out);
    // `PgArgumentBuffer::encode` of the element: its length must fit the protocol's `i32`.
    const std::size_t size = out.size() - at - 4;
    if (auto checked = detail::value_size_checked(size); !checked) {
      return checked;
    }
    const auto length = static_cast<std::uint32_t>(size);
    for (std::size_t i = 0; i < 4; ++i) {
      out[at + i] = static_cast<char>((length >> ((3 - i) * 8)) & 0xFFU);
    }
  }
  return {};
}

std::expected<core::Uuid, std::string> uuid_from_slice(std::string_view bytes) {
  if (bytes.size() != 16) {
    return std::unexpected(
        std::format("invalid length: expected 16 bytes, found {}", bytes.size()));
  }
  std::array<std::uint8_t, 16> raw{};
  std::memcpy(raw.data(), bytes.data(), raw.size());
  return core::Uuid::from_bytes(raw);
}

void put_uuid(const core::Uuid& value, std::string& out) {
  const auto& bytes = value.as_bytes();
  out.append(bytes.begin(), bytes.end());
}

std::expected<std::string, std::string> string_from(std::string_view bytes) {
  if (auto error = utf8_error(bytes)) {
    return std::unexpected(std::move(*error));
  }
  return std::string(bytes);
}

} // namespace

namespace detail {

std::shared_ptr<const TypeInfo> builtin_type(Oid oid) {
  const auto found = builtins().find(oid);
  return found == builtins().end() ? nullptr : found->second;
}

bool has_oid(const TypeInfo& type, Oid oid) { return type.oid == oid; }

std::string_view json_text(std::string_view bytes, const TypeInfo& type) {
  if (type.oid != JSONB) {
    return bytes;
  }
  if (bytes.empty()) {
    throw std::out_of_range("index out of bounds: the len is 0 but the index is 0");
  }
  if (bytes[0] != '\1') {
    throw std::logic_error(std::format("unsupported JSONB format version {}; please open an issue",
                                       static_cast<std::uint8_t>(bytes[0])));
  }
  return bytes.substr(1);
}

std::expected<void, std::string> value_size_checked(std::size_t size) {
  constexpr auto MAX = static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max());
  if (size > MAX) {
    return std::unexpected(std::format(
        "value size would overflow in the binary protocol encoding: {} > {}", size, MAX));
  }
  return {};
}

std::string mismatched_types(std::string_view rust_name, bool optional, std::string_view sql_name,
                             const TypeInfo& type) {
  const std::string rust =
      optional ? std::format("core::option::Option<{}>", rust_name) : std::string(rust_name);
  return std::format("mismatched types; Rust type `{}` (as SQL type `{}`) is not compatible with "
                     "SQL type `{}`",
                     rust, sql_name, type.name);
}

Error column_decode(std::string index, std::string_view source) {
  index += ": ";
  index += source;
  return Error{.kind = ErrorKind::ColumnDecode, .message = std::move(index)};
}

} // namespace detail

std::expected<void, std::string> PgType<bool>::encode(const bool& value, std::string& out) {
  out.push_back(value ? '\1' : '\0');
  return {};
}

std::expected<bool, std::string> PgType<bool>::decode(std::string_view bytes,
                                                      const TypeInfo& /*type*/) {
  if (bytes.empty()) {
    throw std::out_of_range("index out of bounds: the len is 0 but the index is 0");
  }
  return bytes[0] != '\0';
}

std::expected<void, std::string> PgType<std::int16_t>::encode(const std::int16_t& value,
                                                              std::string& out) {
  put_be(out, static_cast<std::uint16_t>(value));
  return {};
}

std::expected<std::int16_t, std::string> PgType<std::int16_t>::decode(std::string_view bytes,
                                                                      const TypeInfo& /*type*/) {
  return narrow_int<std::int16_t>(bytes);
}

std::expected<void, std::string> PgType<std::int32_t>::encode(const std::int32_t& value,
                                                              std::string& out) {
  put_be(out, static_cast<std::uint32_t>(value));
  return {};
}

std::expected<std::int32_t, std::string> PgType<std::int32_t>::decode(std::string_view bytes,
                                                                      const TypeInfo& /*type*/) {
  return narrow_int<std::int32_t>(bytes);
}

std::expected<void, std::string> PgType<std::int64_t>::encode(const std::int64_t& value,
                                                              std::string& out) {
  put_be(out, static_cast<std::uint64_t>(value));
  return {};
}

std::expected<std::int64_t, std::string> PgType<std::int64_t>::decode(std::string_view bytes,
                                                                      const TypeInfo& /*type*/) {
  return int_decode(bytes);
}

std::expected<void, std::string> PgType<float>::encode(const float& value, std::string& out) {
  put_be(out, std::bit_cast<std::uint32_t>(value));
  return {};
}

std::expected<float, std::string> PgType<float>::decode(std::string_view bytes,
                                                        const TypeInfo& /*type*/) {
  require_size(bytes, 4);
  return std::bit_cast<float>(static_cast<std::uint32_t>(read_be(bytes, 4)));
}

std::expected<void, std::string> PgType<double>::encode(const double& value, std::string& out) {
  put_be(out, std::bit_cast<std::uint64_t>(value));
  return {};
}

std::expected<double, std::string> PgType<double>::decode(std::string_view bytes,
                                                          const TypeInfo& /*type*/) {
  require_size(bytes, 8);
  return std::bit_cast<double>(read_be(bytes, 8));
}

bool PgType<std::string>::compatible(const TypeInfo& type) {
  return type.oid == TEXT || type.oid == NAME || type.oid == BPCHAR || type.oid == VARCHAR ||
         type.oid == UNKNOWN || name_eq("citext", type.name);
}

std::expected<void, std::string> PgType<std::string>::encode(const std::string& value,
                                                             std::string& out) {
  out += value;
  return {};
}

std::expected<std::string, std::string> PgType<std::string>::decode(std::string_view bytes,
                                                                    const TypeInfo& /*type*/) {
  return string_from(bytes);
}

std::expected<void, std::string>
PgType<std::vector<std::uint8_t>>::encode(const std::vector<std::uint8_t>& value,
                                          std::string& out) {
  out.append(value.begin(), value.end());
  return {};
}

std::expected<std::vector<std::uint8_t>, std::string>
PgType<std::vector<std::uint8_t>>::decode(std::string_view bytes, const TypeInfo& /*type*/) {
  return std::vector<std::uint8_t>(bytes.begin(), bytes.end());
}

std::expected<void, std::string> PgType<core::Uuid>::encode(const core::Uuid& value,
                                                            std::string& out) {
  put_uuid(value, out);
  return {};
}

std::expected<core::Uuid, std::string> PgType<core::Uuid>::decode(std::string_view bytes,
                                                                  const TypeInfo& /*type*/) {
  return uuid_from_slice(bytes);
}

std::expected<void, std::string> PgType<core::Timestamp>::encode(const core::Timestamp& value,
                                                                 std::string& out) {
  // chrono's whole range is within `i64` microseconds of 2000-01-01, where sqlx's encode error lies
  // beyond. NOLINTNEXTLINE(bugprone-unchecked-optional-access): never empty, as above
  const std::int64_t micros = (value - postgres_epoch()).num_microseconds().value();
  put_be(out, static_cast<std::uint64_t>(micros));
  return {};
}

std::expected<core::Timestamp, std::string>
PgType<core::Timestamp>::decode(std::string_view bytes, const TypeInfo& /*type*/) {
  const auto micros = int_decode(bytes);
  if (!micros) {
    return std::unexpected(micros.error());
  }
  return postgres_epoch() + core::Duration::microseconds(*micros);
}

std::expected<void, std::string> PgType<core::NaiveDate>::encode(const core::NaiveDate& value,
                                                                 std::string& out) {
  // chrono's whole range is within `i32` days of 2000-01-01, where sqlx's encode error lies beyond.
  put_be(out, static_cast<std::uint32_t>(value.to_epoch_days() - POSTGRES_EPOCH_DAYS));
  return {};
}

std::expected<core::NaiveDate, std::string>
PgType<core::NaiveDate>::decode(std::string_view bytes, const TypeInfo& /*type*/) {
  const auto days = narrow_int<std::int32_t>(bytes);
  if (!days) {
    return std::unexpected(days.error());
  }
  const std::int64_t epoch_days = std::int64_t{*days} + POSTGRES_EPOCH_DAYS;
  const auto date = std::in_range<std::int32_t>(epoch_days)
                        ? core::NaiveDate::from_epoch_days(static_cast<std::int32_t>(epoch_days))
                        : std::nullopt;
  if (!date) {
    throw std::logic_error("`NaiveDate + TimeDelta` overflowed");
  }
  return *date;
}

bool PgType<core::Value>::compatible(const TypeInfo& type) {
  return type.oid == JSON || type.oid == JSONB;
}

std::expected<void, std::string> PgType<core::Value>::encode(const core::Value& value,
                                                             std::string& out) {
  out.push_back('\1');
  out += core::json::value_text(value);
  return {};
}

std::expected<core::Value, std::string> PgType<core::Value>::decode(std::string_view bytes,
                                                                    const TypeInfo& type) {
  // sqlx asks for serde_json's `raw_value` feature, so the store's reads have its key rule.
  auto value = core::json::parse_value_slice(
      detail::json_text(bytes, type), core::json::JsonReader::Options{.raw_value_key = true});
  if (!value) {
    return std::unexpected(to_string(value.error()));
  }
  return std::move(*value);
}

std::expected<void, std::string> PgType<std::vector<float>>::encode(const std::vector<float>& value,
                                                                    std::string& out) {
  out.push_back('[');
  for (std::size_t i = 0; i < value.size(); ++i) {
    if (i > 0) {
      out.push_back(',');
    }
    out += core::f32_display(value[i]);
  }
  out.push_back(']');
  return {};
}

bool PgType<std::vector<std::string>>::compatible(const TypeInfo& type) {
  return type.element != nullptr && PgType<std::string>::compatible(*type.element);
}

std::expected<void, std::string>
PgType<std::vector<std::string>>::encode(const std::vector<std::string>& value, std::string& out) {
  return encode_array(value, TEXT, out,
                      [](const std::string& element, std::string& buffer) { buffer += element; });
}

std::expected<std::vector<std::string>, std::string>
PgType<std::vector<std::string>>::decode(std::string_view bytes, const TypeInfo& type) {
  return decode_array<std::string>(bytes, type, string_from);
}

std::expected<void, std::string>
PgType<std::vector<core::Uuid>>::encode(const std::vector<core::Uuid>& value, std::string& out) {
  return encode_array(value, UUID, out, put_uuid);
}

std::expected<std::vector<core::Uuid>, std::string>
PgType<std::vector<core::Uuid>>::decode(std::string_view bytes, const TypeInfo& type) {
  return decode_array<core::Uuid>(bytes, type, uuid_from_slice);
}

} // namespace eros::store
