// SPDX-License-Identifier: MIT
#pragma once

#include "eros/core/json.hpp"

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eros::core {

// chrono's `TimeDelta` (upstream's `chrono::Duration`): whole seconds and a nanosecond part below
// a second, within ±`i64::MAX` milliseconds. Default: zero.
class Duration {
public:
  constexpr Duration() = default;

  // Each throws `std::logic_error` with chrono's message beyond the range.
  static Duration days(std::int64_t days);
  static Duration hours(std::int64_t hours);
  static Duration minutes(std::int64_t minutes);
  static Duration seconds(std::int64_t seconds);
  static Duration microseconds(std::int64_t microseconds);

  // Whole minutes, truncated toward zero.
  [[nodiscard]] std::int64_t num_minutes() const;

  // Whole microseconds, truncated toward zero; nullopt when they overflow an `i64`.
  [[nodiscard]] std::optional<std::int64_t> num_microseconds() const;

  friend constexpr bool operator==(const Duration&, const Duration&) = default;
  friend constexpr auto operator<=>(const Duration&, const Duration&) = default;

private:
  friend class Timestamp;

  constexpr Duration(std::int64_t secs, std::int32_t nanos) : secs_(secs), nanos_(nanos) {}

  static std::optional<Duration> try_new(std::int64_t secs, std::int32_t nanos);
  [[nodiscard]] std::int64_t num_seconds() const;
  [[nodiscard]] std::int32_t subsec_nanos() const;
  [[nodiscard]] Duration neg() const;

  std::int64_t secs_ = 0;
  std::int32_t nanos_ = 0; // [0, 1e9)
};

// chrono's `DateTime<Utc>`: a proleptic Gregorian date from -262143-01-01 to +262142-12-31, the
// second of that day, and its nanoseconds. The nanoseconds reach 1,999,999,999 in a leap second,
// which only the last second of a minute can hold. Default: the Unix epoch.
class Timestamp {
public:
  constexpr Timestamp() = default;

  // `Utc.with_ymd_and_hms`: nullopt for a date or time chrono rejects, a leap second included.
  static std::optional<Timestamp> with_ymd_and_hms(std::int32_t year, std::uint32_t month,
                                                   std::uint32_t day, std::uint32_t hour,
                                                   std::uint32_t min, std::uint32_t sec);

  // Microseconds since the epoch; a leap second reads as the second after it.
  [[nodiscard]] std::int64_t timestamp_micros() const;
  // 1 to 12.
  [[nodiscard]] std::uint32_t month() const;

  // chrono's arithmetic, which knows no leap second but one an operand holds: `+` and `-` stay
  // in a leap second only while the result is within it, and a difference counts a leap second of
  // either operand as a second of its own only against an instant whose time of day falls in a
  // later second, on whatever date. `+` and `-` with a duration throw `std::logic_error` with
  // chrono's message when the result leaves the range.
  friend Timestamp operator+(Timestamp lhs, Duration rhs);
  friend Timestamp operator-(Timestamp lhs, Duration rhs);
  friend Duration operator-(Timestamp lhs, Timestamp rhs);

  friend constexpr bool operator==(const Timestamp&, const Timestamp&) = default;
  friend constexpr auto operator<=>(const Timestamp&, const Timestamp&) = default;

private:
  friend Timestamp utc_now();
  friend std::string format_rfc3339(Timestamp value);
  friend std::optional<Timestamp> parse_rfc3339(std::string_view text);

  constexpr Timestamp(std::int32_t days, std::uint32_t secs, std::uint32_t frac)
      : days_(days), secs_(secs), frac_(frac) {}

  [[nodiscard]] std::optional<Timestamp> checked_add_signed(Duration rhs) const;
  [[nodiscard]] std::optional<Timestamp> checked_sub_signed(Duration rhs) const;
  [[nodiscard]] Duration signed_duration_since(Timestamp rhs) const;

  std::int32_t days_ = 0;  // since 1970-01-01
  std::uint32_t secs_ = 0; // of the day
  std::uint32_t frac_ = 0; // nanoseconds
};

// The current instant: chrono's `Utc::now()`, never a leap second.
Timestamp utc_now();

// UTC, with a `Z` offset and a fraction of 3, 6 or 9 digits when the nanoseconds are not zero:
// the shortest of those that is exact. chrono's `SecondsFormat::AutoSi`. Years outside 0000 to
// 9999 carry a sign; a leap second prints as second 60.
std::string format_rfc3339(Timestamp value);

// Reads the relaxed RFC 3339 form chrono's `DateTime<FixedOffset>::from_str` reads, and converts
// the offset to UTC. Returns nullopt for text chrono rejects, an instant outside chrono's range
// included.
std::optional<Timestamp> parse_rfc3339(std::string_view text);

// A timestamp travels as its RFC 3339 string.
void to_json(Json& j, const Timestamp& value);
void from_json(const Json& j, Timestamp& value);

} // namespace eros::core
