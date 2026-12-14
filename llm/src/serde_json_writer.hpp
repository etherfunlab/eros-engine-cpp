// SPDX-License-Identifier: MIT
#pragma once

// Writing a `serde_json::Value` as text, as serde_json 1.0.151's Display does.

#include "eros/core/json.hpp"

#include <string>

namespace eros::llm::detail {

// The compact text of `value`: no white space, object keys in byte order, strings escaped as
// serde_json escapes them (`"`, `\`, and the control characters, `\u00xx` in lower case where there
// is no short form; everything else, DEL and non-ASCII included, as it is), floats as zmij writes
// them (`detail::float_text`). A float that is not finite is `null`.
std::string value_text(const core::Value& value);

} // namespace eros::llm::detail
