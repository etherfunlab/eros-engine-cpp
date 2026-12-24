// SPDX-License-Identifier: MIT
#pragma once

// From upstream's `holiday.rs`: the window the `[now]` lines look ahead over, and the bound on a
// raw locale value a request carries. The holiday tables and the user's locale are stage 5's.

#include <cstdint>
#include <optional>
#include <string>

namespace eros::server::holiday {

// Days ahead of today that the holiday, birthday and anniversary lines look at.
inline constexpr std::uint8_t LOOKAHEAD_DAYS = 6;

// `bounded_raw`: a raw locale value trimmed; none when absent, blank, or longer than 64 bytes,
// which no time zone or ISO code is.
std::optional<std::string> bounded_raw(const std::optional<std::string>& value);

} // namespace eros::server::holiday
