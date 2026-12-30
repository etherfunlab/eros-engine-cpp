// SPDX-License-Identifier: MIT
#pragma once

// What the holiday table holds, for the tests that compare it with the goldens.

#include "eros/core/time.hpp"
#include "prompt/holiday.hpp"

#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace eros::server::holiday {

// Every country the table names, and every region, in byte order.
std::span<const std::string_view> country_names();
std::span<const std::string_view> region_names();

// The days that have a public holiday in the calendar `holidays_on` reads, ascending.
std::vector<core::NaiveDate> public_days(CountryCode country, std::optional<SubDivision> region);

} // namespace eros::server::holiday
