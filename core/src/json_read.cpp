// SPDX-License-Identifier: MIT
#include "eros/core/json_read.hpp"

#include "eros/core/debug_str.hpp"
#include "eros/core/text.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <variant>

namespace eros::core::json {

namespace {

// serde_json's `ErrorCode` texts.
constexpr std::string_view EOF_WHILE_PARSING_LIST = "EOF while parsing a list";
constexpr std::string_view EOF_WHILE_PARSING_OBJECT = "EOF while parsing an object";
constexpr std::string_view EOF_WHILE_PARSING_STRING = "EOF while parsing a string";
constexpr std::string_view EOF_WHILE_PARSING_VALUE = "EOF while parsing a value";
constexpr std::string_view EXPECTED_COLON = "expected `:`";
constexpr std::string_view EXPECTED_LIST_COMMA_OR_END = "expected `,` or `]`";
constexpr std::string_view EXPECTED_OBJECT_COMMA_OR_END = "expected `,` or `}`";
constexpr std::string_view EXPECTED_SOME_IDENT = "expected ident";
constexpr std::string_view EXPECTED_SOME_VALUE = "expected value";
constexpr std::string_view INVALID_ESCAPE = "invalid escape";
constexpr std::string_view INVALID_NUMBER = "invalid number";
constexpr std::string_view NUMBER_OUT_OF_RANGE = "number out of range";
constexpr std::string_view INVALID_UNICODE_CODE_POINT = "invalid unicode code point";
constexpr std::string_view CONTROL_CHARACTER_WHILE_PARSING_STRING =
    "control character (\\u0000-\\u001F) found while parsing a string";
constexpr std::string_view KEY_MUST_BE_A_STRING = "key must be a string";
constexpr std::string_view LONE_LEADING_SURROGATE_IN_HEX_ESCAPE =
    "lone leading surrogate in hex escape";
constexpr std::string_view TRAILING_COMMA = "trailing comma";
constexpr std::string_view TRAILING_CHARACTERS = "trailing characters";
constexpr std::string_view UNEXPECTED_END_OF_HEX_ESCAPE = "unexpected end of hex escape";
constexpr std::string_view RECURSION_LIMIT_EXCEEDED = "recursion limit exceeded";

// serde_json's `raw::TOKEN`: the key that marks a raw value.
constexpr std::string_view RAW_VALUE_TOKEN = "$serde_json::private::RawValue";

bool is_digit(char c) { return c >= '0' && c <= '9'; }

std::uint8_t digit_of(char c) { return static_cast<std::uint8_t>(c - '0'); }

// serde_json's `overflow!(a * 10 + b, c)`: whether `a * 10 + b` exceeds `c`.
template <class T> bool overflows(T a, T b, T c) {
  return a >= c / 10 && (a > c / 10 || b > c % 10);
}

// `i32` `+` as upstream's release build runs it: no overflow check, so it wraps. serde_json counts
// the digits of a number's exponent this way.
std::int32_t wrapping_add(std::int32_t a, std::int32_t b) {
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) + static_cast<std::uint32_t>(b));
}

std::int32_t saturating_add(std::int32_t a, std::int32_t b) {
  const std::int64_t sum = std::int64_t{a} + std::int64_t{b};
  return static_cast<std::int32_t>(std::clamp<std::int64_t>(
      sum, std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::max()));
}

std::int32_t saturating_sub(std::int32_t a, std::int32_t b) {
  const std::int64_t difference = std::int64_t{a} - std::int64_t{b};
  return static_cast<std::int32_t>(
      std::clamp<std::int64_t>(difference, std::numeric_limits<std::int32_t>::min(),
                               std::numeric_limits<std::int32_t>::max()));
}

// serde_json's `POW10`: 1e0 through 1e308, each the correctly rounded double. `strtod` reads
// `1e<n>` the same in every locale (no decimal point) and rounds correctly in glibc and Apple's
// libc; Apple's libc++ has no floating-point `std::from_chars`.
const std::array<double, 309>& pow10() {
  static const std::array<double, 309> table = [] {
    std::array<double, 309> powers{};
    for (std::size_t i = 0; i < powers.size(); ++i) {
      const std::string text = "1e" + std::to_string(i);
      powers.at(i) = std::strtod(text.c_str(), nullptr);
    }
    return powers;
  }();
  return table;
}

int hex_value(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

std::string expected_suffix(std::string_view expected) {
  return ", expected " + std::string{expected};
}

std::string invalid_type(std::string_view unexpected, std::string_view expected) {
  return "invalid type: " + std::string{unexpected} + expected_suffix(expected);
}

std::string invalid_value(std::string_view unexpected, std::string_view expected) {
  return "invalid value: " + std::string{unexpected} + expected_suffix(expected);
}

// serde's `unknown_variant`: the variant as it was written, then the expected names by `OneOf`.
std::string unknown_variant(std::string_view variant, std::span<const std::string_view> expected) {
  std::string message = "unknown variant `" + std::string{variant} + "`, ";
  if (expected.empty()) {
    return message + "there are no variants";
  }
  message += "expected ";
  if (expected.size() == 1) {
    return message + "`" + std::string{expected[0]} + "`";
  }
  if (expected.size() == 2) {
    return message + "`" + std::string{expected[0]} + "` or `" + std::string{expected[1]} + "`";
  }
  message += "one of ";
  for (std::size_t i = 0; i < expected.size(); ++i) {
    if (i != 0) {
      message += ", ";
    }
    message += "`" + std::string{expected[i]} + "`";
  }
  return message;
}

std::string unexpected_integer(std::uint64_t v) { return "integer `" + std::to_string(v) + "`"; }

std::string unexpected_integer(std::int64_t v) { return "integer `" + std::to_string(v) + "`"; }

std::string unexpected_float(double v) { return "floating point `" + float_text(v) + "`"; }

core::Value read_any(JsonReader& reader) { return reader.read_value(); }

} // namespace

float f64_to_f32(double v) {
  // Halfway between the largest float and 2^128; from there on the nearest is infinity.
  constexpr double F32_OVERFLOW = 0x1.ffffffp127;
  if (std::fabs(v) >= F32_OVERFLOW) {
    return std::copysign(std::numeric_limits<float>::infinity(), static_cast<float>(v));
  }
  return static_cast<float>(v);
}

// The three kinds of number serde_json's parser yields.
struct JsonReader::Number {
  std::variant<double, std::uint64_t, std::int64_t> value;
};

JsonReader::Position JsonReader::position_of_index(std::size_t i) const {
  const std::string_view head = text_.substr(0, i);
  const std::size_t newline = head.rfind('\n');
  const std::size_t start_of_line = newline == std::string_view::npos ? 0 : newline + 1;
  const auto lines =
      std::count(head.begin(), head.begin() + static_cast<std::ptrdiff_t>(start_of_line), '\n');
  return Position{.line = 1 + static_cast<std::size_t>(lines), .column = i - start_of_line};
}

// An error caused by a byte already consumed.
void JsonReader::error(std::string message) const {
  const Position at = position_of_index(index_);
  throw DecodeFailure(
      DecodeError{.message = std::move(message), .line = at.line, .column = at.column});
}

// An error caused by the byte under the cursor, not yet consumed.
void JsonReader::peek_error(std::string message) const {
  const Position at = position_of_index(std::min(text_.size(), index_ + 1));
  throw DecodeFailure(
      DecodeError{.message = std::move(message), .line = at.line, .column = at.column});
}

std::optional<char> JsonReader::peek() const {
  if (index_ < text_.size()) {
    return text_[index_];
  }
  return std::nullopt;
}

char JsonReader::peek_or_null() const { return peek().value_or('\0'); }

char JsonReader::next_char_or_null() {
  if (index_ < text_.size()) {
    return text_[index_++];
  }
  return '\0';
}

std::optional<char> JsonReader::parse_whitespace() {
  while (index_ < text_.size()) {
    const char c = text_[index_];
    if (c != ' ' && c != '\n' && c != '\t' && c != '\r') {
      return c;
    }
    ++index_;
  }
  return std::nullopt;
}

void JsonReader::parse_ident(std::string_view ident) {
  for (const char expected : ident) {
    if (index_ >= text_.size()) {
      error(std::string{EOF_WHILE_PARSING_VALUE});
    }
    if (text_[index_++] != expected) {
      error(std::string{EXPECTED_SOME_IDENT});
    }
  }
}

void JsonReader::parse_object_colon() {
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_OBJECT});
  }
  if (*c != ':') {
    peek_error(std::string{EXPECTED_COLON});
  }
  eat_char();
}

void JsonReader::consume_colon() {
  if (colon_pending_) {
    colon_pending_ = false;
    parse_object_colon();
  }
}

void JsonReader::enter(char /*open*/) {
  --remaining_depth_;
  if (remaining_depth_ == 0) {
    peek_error(std::string{RECURSION_LIMIT_EXCEEDED});
  }
  eat_char();
  first_.push_back(true);
}

void JsonReader::leave() {
  ++remaining_depth_;
  first_.pop_back();
}

// ── Numbers ──────────────────────────────────────────────────────────────────────────────────

JsonReader::Number JsonReader::parse_integer(bool positive) {
  if (index_ >= text_.size()) {
    error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  const char next = text_[index_++];
  if (next == '0') {
    // There can be only one leading '0'.
    if (is_digit(peek_or_null())) {
      peek_error(std::string{INVALID_NUMBER});
    }
    return parse_number(positive, 0);
  }
  if (next < '1' || next > '9') {
    error(std::string{INVALID_NUMBER});
  }
  std::uint64_t significand = digit_of(next);
  while (true) {
    const char c = peek_or_null();
    if (!is_digit(c)) {
      return parse_number(positive, significand);
    }
    const std::uint64_t digit = digit_of(c);
    // Keep the number a `u64` until it would overflow, then parse it as an `f64`.
    if (overflows(significand, digit, std::numeric_limits<std::uint64_t>::max())) {
      return Number{parse_long_integer(positive, significand)};
    }
    eat_char();
    significand = (significand * 10) + digit;
  }
}

JsonReader::Number JsonReader::parse_number(bool positive, std::uint64_t significand) {
  const char c = peek_or_null();
  if (c == '.') {
    return Number{parse_decimal(positive, significand, 0)};
  }
  if (c == 'e' || c == 'E') {
    return Number{parse_exponent(positive, significand, 0)};
  }
  if (positive) {
    return Number{significand};
  }
  // `(significand as i64).wrapping_neg()`; a float on underflow, and for `-0`.
  const auto neg = static_cast<std::int64_t>(0 - significand);
  if (neg >= 0) {
    return Number{-static_cast<double>(significand)};
  }
  return Number{neg};
}

double JsonReader::parse_decimal(bool positive, std::uint64_t significand,
                                 std::int32_t exponent_before) {
  eat_char();
  std::int32_t exponent_after = 0;
  while (is_digit(peek_or_null())) {
    const std::uint64_t digit = digit_of(peek_or_null());
    if (overflows(significand, digit, std::numeric_limits<std::uint64_t>::max())) {
      return parse_decimal_overflow(positive, significand,
                                    wrapping_add(exponent_before, exponent_after));
    }
    eat_char();
    significand = (significand * 10) + digit;
    exponent_after = wrapping_add(exponent_after, -1);
  }
  // At least one digit after the decimal point.
  if (exponent_after == 0) {
    if (peek()) {
      peek_error(std::string{INVALID_NUMBER});
    }
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  const std::int32_t exponent = wrapping_add(exponent_before, exponent_after);
  const char c = peek_or_null();
  if (c == 'e' || c == 'E') {
    return parse_exponent(positive, significand, exponent);
  }
  return f64_from_parts(positive, significand, exponent);
}

double JsonReader::parse_exponent(bool positive, std::uint64_t significand,
                                  std::int32_t starting_exp) {
  eat_char();
  bool positive_exp = true;
  if (peek_or_null() == '+') {
    eat_char();
  } else if (peek_or_null() == '-') {
    eat_char();
    positive_exp = false;
  }
  if (index_ >= text_.size()) {
    error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  const char next = text_[index_++];
  // A digit must follow the exponent's sign.
  if (!is_digit(next)) {
    error(std::string{INVALID_NUMBER});
  }
  std::int32_t exp = digit_of(next);
  while (is_digit(peek_or_null())) {
    const std::int32_t digit = digit_of(peek_or_null());
    eat_char();
    if (overflows(exp, digit, std::numeric_limits<std::int32_t>::max())) {
      return parse_exponent_overflow(positive, significand == 0, positive_exp);
    }
    exp = (exp * 10) + digit;
  }
  const std::int32_t final_exp =
      positive_exp ? saturating_add(starting_exp, exp) : saturating_sub(starting_exp, exp);
  return f64_from_parts(positive, significand, final_exp);
}

// serde_json without `float_roundtrip`: the significand as a double, scaled by powers of ten.
double JsonReader::f64_from_parts(bool positive, std::uint64_t significand,
                                  std::int32_t exponent) const {
  auto f = static_cast<double>(significand);
  while (true) {
    // `exponent.wrapping_abs() as usize`: i32::MIN stays negative and indexes past the table.
    const bool in_table = exponent != std::numeric_limits<std::int32_t>::min() &&
                          static_cast<std::size_t>(std::abs(exponent)) < pow10().size();
    if (in_table) {
      const double pow = pow10().at(static_cast<std::size_t>(std::abs(exponent)));
      if (exponent >= 0) {
        f *= pow;
        if (std::isinf(f)) {
          error(std::string{NUMBER_OUT_OF_RANGE});
        }
      } else {
        f /= pow;
      }
      break;
    }
    if (f == 0.0) {
      break;
    }
    if (exponent >= 0) {
      error(std::string{NUMBER_OUT_OF_RANGE});
    }
    f /= 1e308;
    exponent += 308;
  }
  return positive ? f : -f;
}

double JsonReader::parse_long_integer(bool positive, std::uint64_t significand) {
  std::int32_t exponent = 0;
  while (true) {
    const char c = peek_or_null();
    if (is_digit(c)) {
      eat_char();
      exponent = wrapping_add(exponent, 1);
    } else if (c == '.') {
      return parse_decimal(positive, significand, exponent);
    } else if (c == 'e' || c == 'E') {
      return parse_exponent(positive, significand, exponent);
    } else {
      return f64_from_parts(positive, significand, exponent);
    }
  }
}

double JsonReader::parse_decimal_overflow(bool positive, std::uint64_t significand,
                                          std::int32_t exponent) {
  // The next multiply/add would overflow, so every further digit is ignored.
  while (is_digit(peek_or_null())) {
    eat_char();
  }
  const char c = peek_or_null();
  if (c == 'e' || c == 'E') {
    return parse_exponent(positive, significand, exponent);
  }
  return f64_from_parts(positive, significand, exponent);
}

double JsonReader::parse_exponent_overflow(bool positive, bool zero_significand,
                                           bool positive_exp) {
  // An error instead of infinity.
  if (!zero_significand && positive_exp) {
    error(std::string{NUMBER_OUT_OF_RANGE});
  }
  while (is_digit(peek_or_null())) {
    eat_char();
  }
  return positive ? 0.0 : -0.0;
}

// `deserialize_number`: the number under the cursor, or `invalid type` for anything else.
JsonReader::Number JsonReader::read_number(std::string_view expected) {
  consume_colon();
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*c == '-') {
    eat_char();
    return parse_integer(false);
  }
  if (is_digit(*c)) {
    return parse_integer(true);
  }
  peek_invalid_type(expected);
}

// The `invalid type` error for the value under the cursor, which is read first: a syntax error
// in it comes before the type error.
void JsonReader::peek_invalid_type(std::string_view expected) {
  std::string unexpected;
  switch (peek_or_null()) {
  case 'n':
    eat_char();
    parse_ident("ull");
    unexpected = "null";
    break;
  case 't':
    eat_char();
    parse_ident("rue");
    unexpected = "boolean `true`";
    break;
  case 'f':
    eat_char();
    parse_ident("alse");
    unexpected = "boolean `false`";
    break;
  case '-':
  case '0':
  case '1':
  case '2':
  case '3':
  case '4':
  case '5':
  case '6':
  case '7':
  case '8':
  case '9': {
    const bool positive = peek_or_null() != '-';
    if (!positive) {
      eat_char();
    }
    const Number n = parse_integer(positive);
    unexpected = std::visit(
        [](auto v) {
          if constexpr (std::is_same_v<decltype(v), double>) {
            return unexpected_float(v);
          } else {
            return unexpected_integer(v);
          }
        },
        n.value);
    break;
  }
  case '"':
    eat_char();
    unexpected = "string " + debug_str(parse_str());
    break;
  case '[':
    unexpected = "sequence";
    break;
  case '{':
    unexpected = "map";
    break;
  default:
    peek_error(std::string{EXPECTED_SOME_VALUE});
  }
  error(invalid_type(unexpected, expected));
}

// ── Strings ──────────────────────────────────────────────────────────────────────────────────

// Moves to the next `"`, `\` or control character, or to the end of the text.
void JsonReader::skip_to_escape() {
  while (index_ < text_.size()) {
    const char c = text_[index_];
    if (c == '"' || c == '\\' || static_cast<unsigned char>(c) < 0x20) {
      return;
    }
    ++index_;
  }
}

// The string after an opening `"`, escapes decoded, through its closing `"`. Read from bytes, the
// decoded string must be UTF-8 (checked after the closing quote, as serde_json's `as_str`).
std::string JsonReader::parse_str() {
  std::string out;
  std::size_t start = index_;
  while (true) {
    skip_to_escape();
    if (index_ == text_.size()) {
      error(std::string{EOF_WHILE_PARSING_STRING});
    }
    const char c = text_[index_];
    if (c == '"') {
      out.append(text_.substr(start, index_ - start));
      ++index_;
      if (source_ == Source::Slice && !core::is_valid_utf8(out)) {
        error(std::string{INVALID_UNICODE_CODE_POINT});
      }
      return out;
    }
    if (c == '\\') {
      out.append(text_.substr(start, index_ - start));
      ++index_;
      parse_escape(out);
      start = index_;
    } else {
      ++index_;
      error(std::string{CONTROL_CHARACTER_WHILE_PARSING_STRING});
    }
  }
}

void JsonReader::parse_escape(std::string& out) {
  if (index_ >= text_.size()) {
    error(std::string{EOF_WHILE_PARSING_STRING});
  }
  switch (text_[index_++]) {
  case '"':
    out.push_back('"');
    break;
  case '\\':
    out.push_back('\\');
    break;
  case '/':
    out.push_back('/');
    break;
  case 'b':
    out.push_back('\b');
    break;
  case 'f':
    out.push_back('\f');
    break;
  case 'n':
    out.push_back('\n');
    break;
  case 'r':
    out.push_back('\r');
    break;
  case 't':
    out.push_back('\t');
    break;
  case 'u':
    parse_unicode_escape(out);
    break;
  default:
    error(std::string{INVALID_ESCAPE});
  }
}

// A `\u` escape (the `\u` already read) into a string: surrogates must come as a pair.
void JsonReader::parse_unicode_escape(std::string& out) {
  const std::uint16_t n = decode_hex_escape();
  if (n >= 0xDC00 && n <= 0xDFFF) {
    // A trailing surrogate, which serde_json reports under this name.
    error(std::string{LONE_LEADING_SURROGATE_IN_HEX_ESCAPE});
  }
  if (n < 0xD800 || n > 0xDBFF) {
    core::push_char(out, static_cast<char32_t>(n));
    return;
  }
  // A leading surrogate: a trailing one must follow.
  for (const char expected : {'\\', 'u'}) {
    if (index_ >= text_.size()) {
      error(std::string{EOF_WHILE_PARSING_STRING});
    }
    const char c = text_[index_++];
    if (c != expected) {
      error(std::string{UNEXPECTED_END_OF_HEX_ESCAPE});
    }
  }
  const std::uint16_t n2 = decode_hex_escape();
  if (n2 < 0xDC00 || n2 > 0xDFFF) {
    error(std::string{LONE_LEADING_SURROGATE_IN_HEX_ESCAPE});
  }
  const std::uint32_t code =
      ((static_cast<std::uint32_t>(n - 0xD800) << 10U) | static_cast<std::uint32_t>(n2 - 0xDC00)) +
      0x1'0000U;
  core::push_char(out, static_cast<char32_t>(code));
}

std::uint16_t JsonReader::decode_hex_escape() {
  if (text_.size() - index_ < 4) {
    index_ = text_.size();
    error(std::string{EOF_WHILE_PARSING_STRING});
  }
  std::uint32_t value = 0;
  bool valid = true;
  for (std::size_t i = 0; i < 4; ++i) {
    const int digit = hex_value(text_[index_ + i]);
    valid = valid && digit >= 0;
    value = (value << 4U) | (static_cast<std::uint32_t>(digit) & 0xFU);
  }
  index_ += 4;
  if (!valid) {
    error(std::string{INVALID_ESCAPE});
  }
  return static_cast<std::uint16_t>(value);
}

// A string skipped unread: escapes are checked for form only, and a control character is
// reported at itself rather than after it.
void JsonReader::ignore_str() {
  while (true) {
    skip_to_escape();
    if (index_ == text_.size()) {
      error(std::string{EOF_WHILE_PARSING_STRING});
    }
    const char c = text_[index_];
    if (c == '"') {
      ++index_;
      return;
    }
    if (c != '\\') {
      error(std::string{CONTROL_CHARACTER_WHILE_PARSING_STRING});
    }
    ++index_;
    ignore_escape();
  }
}

void JsonReader::ignore_escape() {
  if (index_ >= text_.size()) {
    error(std::string{EOF_WHILE_PARSING_STRING});
  }
  switch (text_[index_++]) {
  case '"':
  case '\\':
  case '/':
  case 'b':
  case 'f':
  case 'n':
  case 'r':
  case 't':
    break;
  case 'u':
    decode_hex_escape();
    break;
  default:
    error(std::string{INVALID_ESCAPE});
  }
}

void JsonReader::ignore_integer() {
  const char c = next_char_or_null();
  if (c == '0') {
    // There can be only one leading '0'.
    if (is_digit(peek_or_null())) {
      peek_error(std::string{INVALID_NUMBER});
    }
  } else if (c >= '1' && c <= '9') {
    while (is_digit(peek_or_null())) {
      eat_char();
    }
  } else {
    error(std::string{INVALID_NUMBER});
  }
  const char after = peek_or_null();
  if (after == '.') {
    ignore_decimal();
  } else if (after == 'e' || after == 'E') {
    ignore_exponent();
  }
}

void JsonReader::ignore_decimal() {
  eat_char();
  bool at_least_one_digit = false;
  while (is_digit(peek_or_null())) {
    eat_char();
    at_least_one_digit = true;
  }
  if (!at_least_one_digit) {
    peek_error(std::string{INVALID_NUMBER});
  }
  const char c = peek_or_null();
  if (c == 'e' || c == 'E') {
    ignore_exponent();
  }
}

void JsonReader::ignore_exponent() {
  eat_char();
  const char sign = peek_or_null();
  if (sign == '+' || sign == '-') {
    eat_char();
  }
  // A digit must follow the exponent's sign.
  if (!is_digit(next_char_or_null())) {
    error(std::string{INVALID_NUMBER});
  }
  while (is_digit(peek_or_null())) {
    eat_char();
  }
}

// ── Typed reads ──────────────────────────────────────────────────────────────────────────────

std::string JsonReader::read_string() {
  consume_colon();
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*c != '"') {
    peek_invalid_type("a string");
  }
  eat_char();
  return parse_str();
}

std::uint64_t JsonReader::read_u64() {
  const Number n = read_number("u64");
  if (const auto* u = std::get_if<std::uint64_t>(&n.value)) {
    return *u;
  }
  if (const auto* i = std::get_if<std::int64_t>(&n.value)) {
    error(invalid_value(unexpected_integer(*i), "u64"));
  }
  error(invalid_type(unexpected_float(std::get<double>(n.value)), "u64"));
}

std::uint32_t JsonReader::read_u32() {
  const Number n = read_number("u32");
  if (const auto* u = std::get_if<std::uint64_t>(&n.value)) {
    if (*u > std::numeric_limits<std::uint32_t>::max()) {
      error(invalid_value(unexpected_integer(*u), "u32"));
    }
    return static_cast<std::uint32_t>(*u);
  }
  if (const auto* i = std::get_if<std::int64_t>(&n.value)) {
    error(invalid_value(unexpected_integer(*i), "u32"));
  }
  error(invalid_type(unexpected_float(std::get<double>(n.value)), "u32"));
}

std::size_t JsonReader::read_usize() {
  static_assert(sizeof(std::size_t) == sizeof(std::uint64_t), "usize is 64 bits");
  const Number n = read_number("usize");
  if (const auto* u = std::get_if<std::uint64_t>(&n.value)) {
    return *u;
  }
  if (const auto* i = std::get_if<std::int64_t>(&n.value)) {
    error(invalid_value(unexpected_integer(*i), "usize"));
  }
  error(invalid_type(unexpected_float(std::get<double>(n.value)), "usize"));
}

double JsonReader::read_f64() {
  const Number n = read_number("f64");
  return std::visit([](auto v) { return static_cast<double>(v); }, n.value);
}

float JsonReader::read_f32() {
  const Number n = read_number("f32");
  if (const auto* f = std::get_if<double>(&n.value)) {
    return f64_to_f32(*f);
  }
  if (const auto* u = std::get_if<std::uint64_t>(&n.value)) {
    return static_cast<float>(*u);
  }
  return static_cast<float>(std::get<std::int64_t>(n.value));
}

bool JsonReader::read_bool() {
  consume_colon();
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*c == 't') {
    eat_char();
    parse_ident("rue");
    return true;
  }
  if (*c == 'f') {
    eat_char();
    parse_ident("alse");
    return false;
  }
  peek_invalid_type("a boolean");
}

bool JsonReader::read_null() {
  consume_colon();
  if (parse_whitespace() != 'n') {
    return false;
  }
  eat_char();
  parse_ident("ull");
  return true;
}

std::optional<char> JsonReader::peek_value() {
  consume_colon();
  return parse_whitespace();
}

core::Value JsonReader::read_value() {
  consume_colon();
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  switch (*c) {
  case 'n':
    eat_char();
    parse_ident("ull");
    return nullptr;
  case 't':
    eat_char();
    parse_ident("rue");
    return true;
  case 'f':
    eat_char();
    parse_ident("alse");
    return false;
  case '"':
    eat_char();
    return parse_str();
  case '[': {
    enter('[');
    core::Value array = core::Value::array();
    while (next_element()) {
      array.push_back(read_value());
    }
    return array;
  }
  case '{': {
    enter('{');
    core::Value object = core::Value::object();
    auto key = next_key();
    if (key && options_.raw_value_key && *key == RAW_VALUE_TOKEN) {
      return read_raw_value();
    }
    for (; key; key = next_key()) {
      core::Value value = read_value();
      // A repeated key keeps the last value, as `Map::insert` does.
      object[*key] = std::move(value);
    }
    return object;
  }
  default:
    break;
  }
  if (*c != '-' && !is_digit(*c)) {
    peek_error(std::string{EXPECTED_SOME_VALUE});
  }
  const bool positive = *c != '-';
  if (!positive) {
    eat_char();
  }
  const Number n = parse_integer(positive);
  return std::visit([](auto v) { return core::Value(v); }, n.value);
}

// serde's `deserialize_enum` with the derived visitor of a fieldless enum: a string names the
// variant; a map holds the name as its one key, then `null` for the unit, then the closing `}`. An
// unknown name is refused after its closing quote.
std::size_t JsonReader::read_unit_variant(std::span<const std::string_view> variants) {
  const auto variant_of = [this, variants](const std::string& name) {
    const auto found = std::ranges::find(variants, name);
    if (found == variants.end()) {
      error(unknown_variant(name, variants));
    }
    return static_cast<std::size_t>(found - variants.begin());
  };

  consume_colon();
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*c == '"') {
    eat_char();
    return variant_of(parse_str());
  }
  if (*c != '{') {
    peek_error(std::string{EXPECTED_SOME_VALUE});
  }
  enter('{');
  const auto key = parse_whitespace();
  if (!key) {
    peek_error(std::string{EOF_WHILE_PARSING_OBJECT});
  }
  if (*key == '}') {
    peek_error(std::string{EXPECTED_SOME_VALUE});
  }
  if (*key != '"') {
    peek_error(std::string{KEY_MUST_BE_A_STRING});
  }
  eat_char();
  const std::size_t index = variant_of(parse_str());
  parse_object_colon();
  const auto unit = parse_whitespace();
  if (!unit) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*unit != 'n') {
    peek_invalid_type("unit");
  }
  eat_char();
  parse_ident("ull");
  leave();
  const auto end = parse_whitespace();
  if (!end) {
    error(std::string{EOF_WHILE_PARSING_OBJECT});
  }
  if (*end != '}') {
    error(std::string{EXPECTED_SOME_VALUE});
  }
  eat_char();
  return index;
}

// The value of the `raw_value` token, the first key of an open object: a string, read again as
// JSON text from its start (an error in it keeps its place in that text), and then the object's
// closing `}`.
core::Value JsonReader::read_raw_value() {
  consume_colon();
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*c != '"') {
    peek_invalid_type("raw value");
  }
  eat_char();
  auto value = parse_value(parse_str(), options_);
  if (!value) {
    throw DecodeFailure(std::move(value.error()));
  }
  const auto end = parse_whitespace();
  if (!end) {
    peek_error(std::string{EOF_WHILE_PARSING_OBJECT});
  }
  if (*end == ',') {
    peek_error(std::string{TRAILING_COMMA});
  }
  if (*end != '}') {
    peek_error(std::string{TRAILING_CHARACTERS});
  }
  eat_char();
  leave();
  return std::move(*value);
}

// `ignore_value`: one value checked for syntax and dropped, iteratively, with a stack of the open
// containers instead of the recursion limit.
void JsonReader::skip_value() {
  consume_colon();
  std::string frames;
  std::optional<char> enclosing;
  while (true) {
    const auto c = parse_whitespace();
    if (!c) {
      peek_error(std::string{EOF_WHILE_PARSING_VALUE});
    }
    std::optional<char> opened;
    switch (*c) {
    case 'n':
      eat_char();
      parse_ident("ull");
      break;
    case 't':
      eat_char();
      parse_ident("rue");
      break;
    case 'f':
      eat_char();
      parse_ident("alse");
      break;
    case '-':
      eat_char();
      ignore_integer();
      break;
    case '"':
      eat_char();
      ignore_str();
      break;
    case '[':
    case '{':
      if (enclosing) {
        frames.push_back(*enclosing);
        enclosing.reset();
      }
      eat_char();
      opened = c;
      break;
    default:
      if (!is_digit(*c)) {
        peek_error(std::string{EXPECTED_SOME_VALUE});
      }
      ignore_integer();
    }

    bool accept_comma = false;
    char frame = '\0';
    if (opened) {
      frame = *opened;
    } else if (enclosing) {
      accept_comma = true;
      frame = *enclosing;
      enclosing.reset();
    } else if (!frames.empty()) {
      accept_comma = true;
      frame = frames.back();
      frames.pop_back();
    } else {
      return;
    }

    while (true) {
      const auto next = parse_whitespace();
      if (!next) {
        peek_error(std::string{frame == '[' ? EOF_WHILE_PARSING_LIST : EOF_WHILE_PARSING_OBJECT});
      }
      if (*next == ',' && accept_comma) {
        eat_char();
        break;
      }
      const bool closes = (*next == ']' && frame == '[') || (*next == '}' && frame == '{');
      if (!closes) {
        if (accept_comma) {
          peek_error(std::string{frame == '[' ? EXPECTED_LIST_COMMA_OR_END
                                              : EXPECTED_OBJECT_COMMA_OR_END});
        }
        break;
      }
      eat_char();
      if (frames.empty()) {
        return;
      }
      frame = frames.back();
      frames.pop_back();
      accept_comma = true;
    }

    if (frame == '{') {
      const auto quote = parse_whitespace();
      if (!quote) {
        peek_error(std::string{EOF_WHILE_PARSING_OBJECT});
      }
      if (*quote != '"') {
        peek_error(std::string{KEY_MUST_BE_A_STRING});
      }
      eat_char();
      ignore_str();
      const auto colon = parse_whitespace();
      if (!colon) {
        peek_error(std::string{EOF_WHILE_PARSING_OBJECT});
      }
      if (*colon != ':') {
        peek_error(std::string{EXPECTED_COLON});
      }
      eat_char();
    }
    enclosing = frame;
  }
}

// ── Containers ───────────────────────────────────────────────────────────────────────────────

void JsonReader::begin_object(std::string_view expected) {
  consume_colon();
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*c != '{') {
    peek_invalid_type(expected);
  }
  enter('{');
}

void JsonReader::begin_array(std::string_view expected) {
  consume_colon();
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*c != '[') {
    peek_invalid_type(expected);
  }
  enter('[');
}

bool JsonReader::begin_struct(std::string_view expected) {
  consume_colon();
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*c != '{' && *c != '[') {
    peek_invalid_type(expected);
  }
  enter(*c);
  return *c == '{';
}

std::optional<std::string> JsonReader::next_key() {
  if (colon_pending_) {
    throw std::logic_error("JsonReader::next_key before the value of the previous key was read");
  }
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_OBJECT});
  }
  if (*c == '}') {
    eat_char();
    leave();
    return std::nullopt;
  }
  if (first_.back()) {
    first_.back() = false;
    if (*c != '"') {
      peek_error(std::string{KEY_MUST_BE_A_STRING});
    }
  } else if (*c == ',') {
    eat_char();
    const auto after = parse_whitespace();
    if (!after) {
      peek_error(std::string{EOF_WHILE_PARSING_VALUE});
    }
    if (*after == '}') {
      peek_error(std::string{TRAILING_COMMA});
    }
    if (*after != '"') {
      peek_error(std::string{KEY_MUST_BE_A_STRING});
    }
  } else {
    peek_error(std::string{EXPECTED_OBJECT_COMMA_OR_END});
  }
  eat_char();
  std::string key = parse_str();
  colon_pending_ = true;
  return key;
}

bool JsonReader::next_element() {
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_LIST});
  }
  if (*c == ']') {
    eat_char();
    leave();
    return false;
  }
  if (first_.back()) {
    first_.back() = false;
    return true;
  }
  if (*c != ',') {
    peek_error(std::string{EXPECTED_LIST_COMMA_OR_END});
  }
  eat_char();
  const auto after = parse_whitespace();
  if (!after) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*after == ']') {
    peek_error(std::string{TRAILING_COMMA});
  }
  return true;
}

void JsonReader::end_array() {
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_LIST});
  }
  if (*c == ']') {
    eat_char();
    leave();
    return;
  }
  if (*c == ',') {
    eat_char();
    if (parse_whitespace() == ']') {
      peek_error(std::string{TRAILING_COMMA});
    }
  }
  peek_error(std::string{TRAILING_CHARACTERS});
}

void JsonReader::end() {
  if (parse_whitespace()) {
    peek_error(std::string{TRAILING_CHARACTERS});
  }
}

// ── Data errors ──────────────────────────────────────────────────────────────────────────────

void JsonReader::missing_field(std::string_view field) const {
  error("missing field `" + std::string{field} + "`");
}

// serde finishes the object's visit first: the white space after the key is consumed, and a `}`
// there is too, before the position is taken.
void JsonReader::duplicate_field(std::string_view field) {
  if (parse_whitespace() == '}') {
    eat_char();
  }
  error("duplicate field `" + std::string{field} + "`");
}

void JsonReader::invalid_length(std::size_t length, std::string_view expected) const {
  error("invalid length " + std::to_string(length) + expected_suffix(expected));
}

void JsonReader::fail(std::string message) const { error(std::move(message)); }

// ── Free functions ───────────────────────────────────────────────────────────────────────────

std::expected<core::Value, DecodeError> parse_value(std::string_view text,
                                                    JsonReader::Options options) {
  return from_str<core::Value>(text, read_any, options);
}

std::expected<core::Value, DecodeError> parse_value_slice(std::string_view bytes,
                                                          JsonReader::Options options) {
  return from_slice<core::Value>(bytes, read_any, options);
}

namespace {

// zmij's layout of a finite non-zero number given its shortest digits and the decimal exponent of
// the first one: fixed notation with at least one decimal while the exponent is in `fixed`, else
// scientific (`1e+16`, `1.25e-7`).
std::string zmij_layout(bool negative, std::string_view digits, int exponent, int fixed_min,
                        int fixed_max) {
  std::string out = negative ? "-" : "";
  const auto length = static_cast<int>(digits.size());
  if (exponent >= fixed_min && exponent <= fixed_max) {
    if (exponent >= length - 1) {
      out += digits;
      out.append(static_cast<std::size_t>(exponent - (length - 1)), '0');
      out += ".0";
    } else if (exponent >= 0) {
      const auto point = static_cast<std::size_t>(exponent) + 1;
      out += digits.substr(0, point);
      out += '.';
      out += digits.substr(point);
    } else {
      out += "0.";
      out.append(static_cast<std::size_t>(-exponent - 1), '0');
      out += digits;
    }
    return out;
  }
  out += digits[0];
  if (length > 1) {
    out += '.';
    out += digits.substr(1);
  }
  out += exponent >= 0 ? "e+" : "e-";
  out += std::to_string(std::abs(exponent));
  return out;
}

// The shortest round-trip digits of `x` (finite, positive) and the decimal exponent of the first.
template <class Float> std::pair<std::string, int> shortest_digits(Float x) {
  std::array<char, 40> buffer{};
  const auto [end, ec] =
      std::to_chars(buffer.data(), buffer.data() + buffer.size(), x, std::chars_format::scientific);
  const std::string_view sci(buffer.data(), static_cast<std::size_t>(end - buffer.data()));
  const std::size_t e_at = sci.find('e');
  std::string digits{sci.substr(0, 1)};
  if (e_at > 1) {
    digits += sci.substr(2, e_at - 2);
  }
  std::string_view exponent_text = sci.substr(e_at + 1);
  if (exponent_text.starts_with('+')) {
    exponent_text.remove_prefix(1);
  }
  int exponent = 0;
  std::from_chars(exponent_text.data(), exponent_text.data() + exponent_text.size(), exponent);
  return {std::move(digits), exponent};
}

} // namespace

std::string float_text(double x) {
  if (std::isnan(x)) {
    return "NaN";
  }
  if (std::isinf(x)) {
    return x > 0 ? "inf" : "-inf";
  }
  if (x == 0) {
    return std::signbit(x) ? "-0.0" : "0.0";
  }
  const auto [digits, exponent] = shortest_digits(std::fabs(x));
  return zmij_layout(std::signbit(x), digits, exponent, -5, 15);
}

std::string f32_text(float x) {
  if (!std::isfinite(x)) {
    return "null";
  }
  if (x == 0) {
    return std::signbit(x) ? "-0.0" : "0.0";
  }
  const auto [digits, exponent] = shortest_digits(std::fabs(x));
  return zmij_layout(std::signbit(x), digits, exponent, -6, 12);
}

std::string invalid_type_float(double x, std::string_view expected) {
  return invalid_type(unexpected_float(x), expected);
}

std::string invalid_type_str(std::string_view s, std::string_view expected) {
  return invalid_type("string " + debug_str(s), expected);
}

} // namespace eros::core::json
