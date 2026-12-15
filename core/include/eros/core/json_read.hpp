// SPDX-License-Identifier: MIT
#pragma once

// Decoding JSON text the way `serde_json::from_str` 1.0.151 does with serde's derived
// `Deserialize`: one pass over the text, in serde_json's order of checks, so that the first error
// — its message, line and column — is the one serde_json reports. serde_json is built without
// `float_roundtrip` and `arbitrary_precision`, so numbers take its fast path: a decimal is the
// `u64` of its first 19 or 20 significant digits scaled by a power of ten, not the correctly
// rounded double.
//
// A wire struct is read by a function `T read_t(JsonReader&)` that does what serde's derive does:
//
//   r.begin_object("struct T");
//   std::optional<std::string> name;
//   while (auto key = r.next_key()) {
//     if (*key == "name") {
//       if (name) { r.duplicate_field("name"); }
//       name = r.read_string();
//     } else {
//       r.skip_value();
//     }
//   }
//   if (!name) { r.missing_field("name"); }
//
// `next_key` returning nothing has consumed the closing `}`, and `next_element` returning false
// the closing `]`, so an error raised after them is placed where serde places it.
//
// The input is read as one of serde_json's two in-memory sources. `Source::Str` (`from_str`) is
// text known to be valid UTF-8, a Rust `&str`, and is never checked. `Source::Slice`
// (`from_slice`, which reqwest's `Response::json` calls) is bytes: a string that is decoded (a
// value or a key) must be valid UTF-8 once its escapes are applied, else `invalid unicode code
// point` after its closing quote; a string that is skipped is not checked.
//
// serde_json's `raw_value` feature, which Cargo turns on for every crate of upstream's executable
// (axum and sqlx ask for it), changes one thing a reader sees: a `Value` whose first key is
// `$serde_json::private::RawValue` is the JSON text that key's string holds. `Options` turns it on.

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::core::json {

// A JSON decode failure as serde_json 1.0.151 reports it: the message (an `ErrorCode`'s text, or
// serde's wording of a data error) and the position of the byte that ended the decode.
struct DecodeError {
  std::string message;
  // 1-based; 0 when the error has no position.
  std::size_t line = 0;
  // The number of bytes between the start of the line and the position.
  std::size_t column = 0;

  bool operator==(const DecodeError&) const = default;
};

// serde_json's Display: `<message> at line <line> column <column>`, or the message alone when the
// error has no position.
inline std::string to_string(const DecodeError& error) {
  if (error.line == 0) {
    return error.message;
  }
  return error.message + " at line " + std::to_string(error.line) + " column " +
         std::to_string(error.column);
}

// Rust's `f64 as f32`: the nearest float, and infinity (of the sign of `v`) beyond the largest one.
float f64_to_f32(double v);

// A decode error on its way out of a read; `from_str` returns it.
class DecodeFailure : public std::exception {
public:
  explicit DecodeFailure(DecodeError error) : error_(std::move(error)) {}
  [[nodiscard]] const char* what() const noexcept override { return "JSON decode error"; }
  [[nodiscard]] const DecodeError& error() const { return error_; }

private:
  DecodeError error_;
};

class JsonReader {
public:
  // `from_str` or `from_slice` (see the top of this file).
  enum class Source : std::uint8_t { Str, Slice };

  // The serde_json features a read follows (see the top of this file).
  struct Options {
    bool raw_value_key = false;
  };

  // The reader keeps a view of `text`.
  explicit JsonReader(std::string_view text, Source source = Source::Str)
      : text_(text), source_(source) {}
  JsonReader(std::string_view text, Source source, Options options)
      : text_(text), source_(source), options_(options) {}
  explicit JsonReader(core::StringTemporary auto&&, Source = Source::Str) = delete;
  JsonReader(core::StringTemporary auto&&, Source, Options) = delete;

  // `String`, `u64`, `u32`, `usize`, `f64`, `f32`, `bool`: one value of that type, with serde's
  // `invalid type` / `invalid value` error for any other.
  std::string read_string();
  std::uint64_t read_u64();
  std::uint32_t read_u32();
  std::size_t read_usize();
  double read_f64();
  float read_f32();
  bool read_bool();
  // `serde_json::Value`.
  core::Value read_value();
  // A fieldless enum serde derives, externally tagged: `"name"` or `{"name": null}`, with serde's
  // `unknown variant` error naming `variants`. The index of the variant read.
  std::size_t read_unit_variant(std::span<const std::string_view> variants);
  // `IgnoredAny`, as an unknown field is skipped: the value is checked for syntax only, and
  // without the recursion limit.
  void skip_value();
  // `Option<T>`: true (and the `null` consumed) for none; false leaves a value for the read of T.
  bool read_null();
  // The first character of the next value, with white space skipped and nothing read; nothing at
  // the end of the text. For a type that serde reads as an untagged enum: which variant can take a
  // value depends on how it starts.
  std::optional<char> peek_value();

  // A map (`{` only) or a sequence (`[` only); `expected` names the type for `invalid type`
  // (`"a map"`, `"a sequence"`).
  void begin_object(std::string_view expected);
  void begin_array(std::string_view expected);
  // A derived struct (`expected` is `"struct T"`), which serde also reads from a sequence of its
  // fields in declaration order: true for `{`, false for `[`.
  bool begin_struct(std::string_view expected);
  // The next key of the open object, or nothing when it ends (the `}` consumed).
  std::optional<std::string> next_key();
  // Whether the open array has another element (the `,` before it consumed); false when it ends
  // (the `]` consumed).
  bool next_element();
  // The end of an array read to a fixed length (a struct read from a sequence): the `]`, else
  // `trailing characters` (or `trailing comma`).
  void end_array();
  // The end of the text: only white space may follow the value.
  void end();

  // Data errors, raised by the reader of a derived type. `missing_field` and `invalid_length` come
  // after `next_key` / `next_element` has ended the container; `duplicate_field` right after
  // `next_key` returned the key; `fail` right after the value it rejects.
  [[noreturn]] void missing_field(std::string_view field) const;
  [[noreturn]] void duplicate_field(std::string_view field);
  [[noreturn]] void invalid_length(std::size_t length, std::string_view expected) const;
  [[noreturn]] void fail(std::string message) const;

private:
  struct Position {
    std::size_t line;
    std::size_t column;
  };
  struct Number;

  [[nodiscard]] Position position_of_index(std::size_t i) const;
  [[noreturn]] void error(std::string message) const;
  [[noreturn]] void peek_error(std::string message) const;

  [[nodiscard]] std::optional<char> peek() const;
  [[nodiscard]] char peek_or_null() const;
  char next_char_or_null();
  void eat_char() { ++index_; }
  std::optional<char> parse_whitespace();
  void parse_ident(std::string_view ident);
  void parse_object_colon();
  void consume_colon();
  void enter(char open);
  void leave();

  Number parse_integer(bool positive);
  Number parse_number(bool positive, std::uint64_t significand);
  double parse_decimal(bool positive, std::uint64_t significand, std::int32_t exponent_before);
  double parse_exponent(bool positive, std::uint64_t significand, std::int32_t starting_exp);
  [[nodiscard]] double f64_from_parts(bool positive, std::uint64_t significand,
                                      std::int32_t exponent) const;
  double parse_long_integer(bool positive, std::uint64_t significand);
  double parse_decimal_overflow(bool positive, std::uint64_t significand, std::int32_t exponent);
  double parse_exponent_overflow(bool positive, bool zero_significand, bool positive_exp);
  Number read_number(std::string_view expected);
  core::Value read_raw_value();
  [[noreturn]] void peek_invalid_type(std::string_view expected);

  void skip_to_escape();
  std::string parse_str();
  void parse_escape(std::string& out);
  void parse_unicode_escape(std::string& out);
  std::uint16_t decode_hex_escape();
  void ignore_str();
  void ignore_escape();
  void ignore_integer();
  void ignore_decimal();
  void ignore_exponent();

  std::string_view text_;
  Source source_;
  Options options_;
  std::size_t index_ = 0;
  // serde_json's recursion limit: the 128th nested array or object is refused.
  std::uint8_t remaining_depth_ = 128;
  // A key was read and its `:` not yet.
  bool colon_pending_ = false;
  // Per open container, outermost first: whether no element or key has been read from it yet.
  std::vector<bool> first_;
};

// `read` over `text` as `source`, then the end of the text.
template <class T>
std::expected<T, DecodeError> decode(std::string_view text, JsonReader::Source source,
                                     T (*read)(JsonReader&), JsonReader::Options options = {}) {
  JsonReader reader(text, source, options);
  try {
    T value = read(reader);
    reader.end();
    return value;
  } catch (const DecodeFailure& failure) {
    return std::unexpected(failure.error());
  }
}

// `serde_json::from_str::<T>`: `text` is valid UTF-8.
template <class T>
std::expected<T, DecodeError> from_str(std::string_view text, T (*read)(JsonReader&),
                                       JsonReader::Options options = {}) {
  return decode(text, JsonReader::Source::Str, read, options);
}

// `serde_json::from_slice::<T>`: `bytes` may hold invalid UTF-8.
template <class T>
std::expected<T, DecodeError> from_slice(std::string_view bytes, T (*read)(JsonReader&),
                                         JsonReader::Options options = {}) {
  return decode(bytes, JsonReader::Source::Slice, read, options);
}

// `serde_json::from_str::<Value>` and `serde_json::from_slice::<Value>`.
std::expected<core::Value, DecodeError> parse_value(std::string_view text,
                                                    JsonReader::Options options = {});
std::expected<core::Value, DecodeError> parse_value_slice(std::string_view bytes,
                                                          JsonReader::Options options = {});

// A fieldless enum serde derives, read through its table of wire strings (`enum_to_json`'s).
template <class E, std::size_t N>
E read_unit_enum(JsonReader& reader, const std::array<Wire<E>, N>& table) {
  std::array<std::string_view, N> variants{};
  std::ranges::transform(table, variants.begin(), &Wire<E>::second);
  return table.at(reader.read_unit_variant(variants)).first;
}

// How serde_json writes a float inside an error message (`Unexpected::Float`): the shortest
// decimal that reads back to `x`, in fixed notation with at least one decimal (`1.0`, `0.00001`)
// when its decimal exponent is in -5..=15, else in scientific notation (`1e+16`, `1.25e-7`).
std::string float_text(double x);

// How serde_json writes an `f32` (zmij's `f32` form): the shortest decimal that reads back to the
// same float, in fixed notation with at least one decimal (`0.7`, `100.0`) when its decimal
// exponent is in -6..=12, else in scientific notation (`1e+13`, `1.5e-7`); `null` for a float that
// is not finite. Not the same text as `float_text` of the float widened: its bounds are -5..=15.
std::string f32_text(float x);

// serde's `invalid type: <unexpected>, expected <expected>` for a float and a string.
std::string invalid_type_float(double x, std::string_view expected);
std::string invalid_type_str(std::string_view s, std::string_view expected);

} // namespace eros::core::json
