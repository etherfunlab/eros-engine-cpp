// SPDX-License-Identifier: MIT
#pragma once

#include "eros/core/time.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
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

// A local date and time of day, to the second: chrono's `NaiveDateTime`. The time is a valid one.
struct LocalDateTime {
  NaiveDate date;
  std::uint32_t hour = 0;
  std::uint32_t minute = 0;
  std::uint32_t second = 0;
};

// chrono's `LocalResult<DateTime<Tz>>`: the instants a local time names. None when a change of the
// offset skips it, two when one repeats it, else one, which is then both.
struct LocalResult {
  std::optional<Timestamp> earliest;
  std::optional<Timestamp> latest;

  // The instant of a local time that names just one.
  [[nodiscard]] std::optional<Timestamp> single() const {
    return earliest == latest ? earliest : std::nullopt;
  }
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
  friend LocalResult local_to_utc(const Zone& zone, const LocalDateTime& local);

private:
  explicit Zone(std::size_t index) : index_(index) {}

  std::size_t index_; // into the table's zones
};

// `zone.from_local_datetime(&local)`.
LocalResult local_to_utc(const Zone& zone, const LocalDateTime& local);

} // namespace eros::core::tz
