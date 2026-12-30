// SPDX-License-Identifier: MIT
#include "prompt/birthday.hpp"

#include "eros/core/text.hpp"

#include <algorithm>

namespace eros::server::birthday {

std::optional<Birthday> Birthday::parse(std::string_view s) {
  const std::string_view trimmed = core::trim(s);
  const auto dash = trimmed.find('-');
  if (dash == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view m = trimmed.substr(0, dash);
  const std::string_view d = trimmed.substr(dash + 1);
  const auto two_digits = [](std::string_view p) {
    return p.size() == 2 && std::ranges::all_of(p, [](char b) { return b >= '0' && b <= '9'; });
  };
  if (!two_digits(m) || !two_digits(d)) {
    return std::nullopt;
  }
  const auto number = [](std::string_view p) {
    return static_cast<std::uint32_t>(((p[0] - '0') * 10) + (p[1] - '0'));
  };
  const std::uint32_t month = number(m);
  const std::uint32_t day = number(d);
  // 2000 is a leap year, so 02-29 is accepted.
  if (!core::NaiveDate::from_ymd_opt(2000, month, day)) {
    return std::nullopt;
  }
  return Birthday{month, day};
}

bool Birthday::falls_on(core::NaiveDate date) const {
  if (date.month() == month_ && date.day() == day_) {
    return true;
  }
  return month_ == 2 && day_ == 29 && date.month() == 2 && date.day() == 28 &&
         !core::NaiveDate::from_ymd_opt(date.year(), 2, 29);
}

std::optional<std::uint8_t> Birthday::days_until(core::NaiveDate today, std::uint8_t window) const {
  for (unsigned ahead = 0; ahead <= window; ++ahead) {
    const auto date = today.checked_add_days(ahead);
    if (date && falls_on(*date)) {
      return static_cast<std::uint8_t>(ahead);
    }
  }
  return std::nullopt;
}

} // namespace eros::server::birthday
