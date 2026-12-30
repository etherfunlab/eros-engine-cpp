// SPDX-License-Identifier: MIT
#pragma once

// TOML text as the document serde sees it from `toml` 0.8.23: the grammar and the table rules of
// `toml_edit` 0.22.27 (TOML 1.0), read into `Json`.

#include "eros/core/json.hpp"

#include <cstddef>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace eros::llm::detail {

// A range of bytes of the text.
struct TomlSpan {
  std::size_t start = 0;
  std::size_t end = 0;

  bool operator==(const TomlSpan&) const = default;
};

// A document and where toml's deserializer places each entry of its root table, in the order of
// `document`'s members: a value's text; for a table, the header that defines it or else the key
// in the path or dotted key that made it; for an array of tables, its first header.
struct SpannedToml {
  core::Json document;
  std::vector<TomlSpan> spans;
};

// `parse_toml` with the places of the root table's entries.
std::expected<SpannedToml, std::string> parse_toml_spanned(std::string_view text);

// toml 0.8.23's Display of an error at `span` of `text` (toml_edit's `TomlError`): `TOML parse
// error at line L, column C`, the line under a gutter as wide as its number, carets under the span
// (at least one, at most to one past the line), then `message` and a new line. A deserializer's
// error about the whole document has the span `{0, text.size()}`.
std::string toml_error_text(std::string_view text, TomlSpan span, std::string_view message);

// The document `text` holds, or the error text on a document `toml` refuses.
//
// - Tables are objects in the order their keys first appear, arrays are arrays, integers are
//   `int64`, floats are `double` (infinities and NaN kept), booleans and strings as written.
// - A date-time is `{"$__toml_private_datetime": "<its TOML text>"}`, the text `toml_datetime`
//   writes (`T` between date and time, a fraction without trailing zeros, `Z` or `±hh:mm`).
// - `text` must be UTF-8: `toml` only takes a `&str`, and a text that is not is refused.
// - The error text follows `toml`'s layout (`TOML parse error at line L, column C`, the line, a
//   caret, the message); its wording is the port's own.
std::expected<core::Json, std::string> parse_toml(std::string_view text);

// Whether `value` is the one-key table `parse_toml` makes of a date-time.
bool is_toml_datetime(const core::Json& value);

// What `{}` writes for a `toml::Value` held as `value` (toml 0.8.23 through `toml_edit` 0.22.27's
// encoder): inline tables with their keys in byte order (`{ a = 1, b = [1, 2] }`), arrays as
// `[1, 2]`, a string as a basic, literal or multi-line string by what it holds, a float with a
// point (`2.0`, `inf`, `nan`) and a key bare or quoted. A date-time is its text as an element of an
// array and a one-key table anywhere else, as `toml` writes it.
std::string toml_value_text(const core::Json& value);

} // namespace eros::llm::detail
