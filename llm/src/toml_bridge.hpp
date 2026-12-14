// SPDX-License-Identifier: MIT
#pragma once

// TOML text as the document serde sees it from `toml` 0.8.23: the grammar and the table rules of
// `toml_edit` 0.22.27 (TOML 1.0), read into `Json`.

#include "eros/core/json.hpp"

#include <expected>
#include <string>
#include <string_view>

namespace eros::llm::detail {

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
