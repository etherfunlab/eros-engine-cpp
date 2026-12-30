// SPDX-License-Identifier: MIT
#pragma once

#include <string>
#include <string_view>

namespace eros::server::config {

// An `OsStr`'s `{:?}` on Unix: the text quoted and escaped as `char::escape_debug` escapes it, each
// byte that is not UTF-8 written `\xNN`.
std::string os_str_debug(std::string_view bytes);

// The Display of `VarError::NotUnicode` for a value of `bytes`: `environment variable was not valid
// unicode: ` and `os_str_debug` of the value.
std::string not_unicode_text(std::string_view bytes);

} // namespace eros::server::config
