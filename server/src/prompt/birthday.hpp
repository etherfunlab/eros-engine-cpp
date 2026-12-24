// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `birthday.rs`: the persona's birthday, `art_metadata.birthday` as `"MM-DD"`, no year.
// Feeds the `[now]` birthday line.

#include "eros/core/time.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace eros::server::birthday {

// A month-day. `02-29` is kept as written; `falls_on` folds it to `02-28` in a common year.
class Birthday {
public:
  // `"MM-DD"`, zero-padded, a real day in a leap year; surrounding white space ignored. Anything
  // else is no birthday.
  static std::optional<Birthday> parse(std::string_view s);

  // Whether `date` is this birthday. `02-29` falls on `02-28` in a common year.
  [[nodiscard]] bool falls_on(core::NaiveDate date) const;

  // Days from `today` to the next birthday, when it falls within `0..=window`.
  [[nodiscard]] std::optional<std::uint8_t> days_until(core::NaiveDate today,
                                                       std::uint8_t window) const;

  [[nodiscard]] std::uint32_t month() const { return month_; }
  [[nodiscard]] std::uint32_t day() const { return day_; }

  bool operator==(const Birthday&) const = default;

private:
  Birthday(std::uint32_t month, std::uint32_t day) : month_(month), day_(day) {}

  std::uint32_t month_;
  std::uint32_t day_;
};

} // namespace eros::server::birthday
