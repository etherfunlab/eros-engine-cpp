// SPDX-License-Identifier: MIT
#pragma once

// The helpers of upstream's crate root (`lib.rs`) that the audit payloads of the insight chains
// share.

#include "eros/core/json.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eros::store::repo {

// How many characters of an unparseable reply a `parse_error` audit row keeps.
inline constexpr std::size_t RAW_PAYLOAD_MAX_CHARS = 2000;

// `parse_error_payload`: `{"raw": ...}` with the reply's first `RAW_PAYLOAD_MAX_CHARS` characters.
core::Value parse_error_payload(std::string_view raw);

// `existing_keys`: the names of the fields the profile held when a structuring call was made, in
// byte order; none for no profile or a value that is no object.
std::vector<std::string> existing_keys(const std::optional<core::Value>& existing);

} // namespace eros::store::repo
