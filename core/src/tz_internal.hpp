// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace eros::core::tz {

// How many names the table holds.
std::size_t zone_count();

// The instants at which the zone named `name` changes its offset or abbreviation, ascending;
// empty for a name the table does not hold.
std::span<const std::int64_t> transitions(std::string_view name);

} // namespace eros::core::tz
