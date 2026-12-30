// SPDX-License-Identifier: MIT
#pragma once

// Rust 1.98.1's `{:?}` of a string, where upstream writes one into a message.

#include <string>
#include <string_view>

namespace eros::core::json {

// Rust's `{:?}` of a string, quotes included: `"`, `\`, tab, CR, LF and NUL as backslash escapes,
// other control, white space, format, private-use, unassigned and grapheme-extending code points
// as `\u{hex}`.
std::string debug_str(std::string_view s);

} // namespace eros::core::json
