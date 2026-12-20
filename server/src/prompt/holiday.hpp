// SPDX-License-Identifier: MIT
#pragma once

// From upstream's `holiday.rs`, the window the `[now]` lines look ahead over. The holiday tables
// and the user's locale are stage 5's.

#include <cstdint>

namespace eros::server::holiday {

// Days ahead of today that the holiday, birthday and anniversary lines look at.
inline constexpr std::uint8_t LOOKAHEAD_DAYS = 6;

} // namespace eros::server::holiday
