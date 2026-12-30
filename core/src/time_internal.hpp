// SPDX-License-Identifier: MIT
#pragma once

// The calendar arithmetic `time` shares with `tz`.

#include <cstdint>

namespace eros::core {

struct DivMod {
  std::int64_t quotient;
  std::int64_t remainder;
};

// Division rounding toward negative infinity, so the remainder is never negative; `divisor` > 0.
constexpr DivMod floor_divmod(std::int64_t dividend, std::int64_t divisor) {
  std::int64_t quotient = dividend / divisor;
  std::int64_t remainder = dividend % divisor;
  if (remainder < 0) {
    remainder += divisor;
    --quotient;
  }
  return {.quotient = quotient, .remainder = remainder};
}

struct Civil {
  std::int64_t year;
  std::uint32_t month;
  std::uint32_t day;
};

// The proleptic Gregorian date `days` after 1970-01-01 (Howard Hinnant's `civil_from_days`).
constexpr Civil civil_from_days(std::int64_t days) {
  const std::int64_t z = days + 719'468;
  const std::int64_t era = (z >= 0 ? z : z - 146'096) / 146'097;
  const auto doe = static_cast<std::uint32_t>(z - (era * 146'097));
  const std::uint32_t yoe = (doe - (doe / 1460) + (doe / 36'524) - (doe / 146'096)) / 365;
  const std::uint32_t doy = doe - ((365 * yoe) + (yoe / 4) - (yoe / 100));
  const std::uint32_t mp = ((5 * doy) + 2) / 153;
  const std::uint32_t month = mp < 10 ? mp + 3 : mp - 9;
  return {
      .year = std::int64_t{yoe} + (era * 400) + (month <= 2 ? 1 : 0),
      .month = month,
      .day = doy - (((153 * mp) + 2) / 5) + 1,
  };
}

} // namespace eros::core
