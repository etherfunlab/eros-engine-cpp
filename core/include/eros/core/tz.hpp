// SPDX-License-Identifier: MIT
#pragma once

#include "eros/core/time.hpp"

#include <cstddef>
#include <expected>
#include <string>
#include <string_view>

namespace eros::core::tz {

// What chrono gives for an instant in a chrono-tz zone, `utc.with_timezone(&tz)`: the local date
// and time as its `Datelike` and `Timelike` read them, which go one day past chrono's date range
// at its ends rather than fail.
struct LocalTime {
  int year;
  int month;
  int day;
  int hour;
  int minute;
  int second;
  int weekday;        // Monday is 0: chrono's `num_days_from_monday`.
  int offset_seconds; // Local minus UTC.
  // The offset's Display: the database's abbreviation, or `+08`, `-0330` where it has none.
  std::string abbreviation;

  bool operator==(const LocalTime&) const = default;
};

// chrono-tz 0.10.4's `Tz`: one of the zones it knows (default features, as upstream builds it),
// read from the table `tools/tz-golden` writes from that crate. After its last transition (2099
// at the latest) a zone keeps its last offset for ever, as chrono-tz's does.
class Zone {
public:
  // `name.parse::<Tz>()`: the exact name of a zone or alias, case and white space included. The
  // error is the Display of chrono-tz's `ParseError`.
  static std::expected<Zone, std::string> from_name(std::string_view name);

  // `Tz::name`: the name the zone was parsed from.
  [[nodiscard]] std::string_view name() const;

  [[nodiscard]] LocalTime at(Timestamp instant) const;

  // `instant.with_timezone(&tz).date_naive()`. Throws `std::logic_error` with chrono's panic
  // message where the local date leaves chrono's range, within a day of its ends.
  [[nodiscard]] NaiveDate local_date(Timestamp instant) const;

  friend bool operator==(const Zone&, const Zone&) = default;

private:
  explicit Zone(std::size_t index) : index_(index) {}

  std::size_t index_; // into the table's zones
};

} // namespace eros::core::tz
