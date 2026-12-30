// SPDX-License-Identifier: MIT
#pragma once

// The `cron` crate 0.12.1, as upstream's snapshot sweeper uses it.

#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <set>
#include <string>
#include <string_view>

namespace eros::server::cron {

// `cron::Schedule`: seconds, minutes, hours, days of the month, months, days of the week and, if
// given, years from 1970 to 2100; or one of `@yearly`, `@monthly`, `@weekly`, `@daily`, `@hourly`.
//
// - A field is a list of `*`, numbers, names, ranges and any of these but a single name with a step
//   (`*/5`, `10-20/2`, `Mon-Fri/2`; `5/10` counts from 5 to the field's end). `?` stands for `*` in
//   the two day fields. Sunday is day 1 of the week.
// - A day must match both day fields.
class Schedule {
public:
  // `Schedule::from_str`. The error is the Display of the crate's, one text for every cause.
  static std::expected<Schedule, std::string> parse(std::string_view expression);

  // `schedule.after(&instant.with_timezone(&zone)).next()`: the first whole second at least a
  // second after `instant` whose local time in `zone` matches; none when the years run out. A local
  // time that a change of the clocks skips or repeats never matches. As in the crate, the search of
  // the first year the schedule names begins at `instant`'s month, day and time of day, even when
  // that year is a later one.
  [[nodiscard]] std::optional<core::Timestamp> next_after(const core::tz::Zone& zone,
                                                          core::Timestamp instant) const;

private:
  using Ordinals = std::set<std::uint32_t>;

  Schedule() = default;

  // Each reads the whole expression, or gives false.
  bool read_shorthand(std::string_view in);
  bool read_longhand(std::string_view in);

  Ordinals seconds_;
  Ordinals minutes_;
  Ordinals hours_;
  Ordinals days_of_month_;
  Ordinals months_;
  Ordinals days_of_week_;
  Ordinals years_;
};

} // namespace eros::server::cron
