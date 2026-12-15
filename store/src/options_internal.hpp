// SPDX-License-Identifier: MIT
#pragma once

// The password file lookup of sqlx-postgres 0.8.6 `options/pgpass.rs`.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eros::store::detail {

// `find_next_field`: the next `:`-delimited field of `line`, with `\` escapes resolved; `line` then
// starts after the delimiter. Nothing, with `line` unchanged, when no unescaped `:` is left.
std::optional<std::string> find_next_field(std::string_view& line);

// `load_password_from_line`: the password of a `host:port:database:username:password` line, when
// the first four fields equal the arguments or are `*`.
std::optional<std::string> load_password_from_line(std::string_view line, std::string_view host,
                                                   std::uint16_t port, std::string_view username,
                                                   std::optional<std::string_view> database);

// `load_password_from_reader`: the first line of a password file's text that gives a password.
// Reading stops at a line that is not UTF-8.
std::optional<std::string> load_password_from_reader(std::string_view contents,
                                                     std::string_view host, std::uint16_t port,
                                                     std::string_view username,
                                                     std::optional<std::string_view> database);

} // namespace eros::store::detail
