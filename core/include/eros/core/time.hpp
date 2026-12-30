// SPDX-License-Identifier: MIT
#pragma once

#include "eros/core/json.hpp"

#include <compare>
#include <cstdint>
#include <expected>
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

  // Whole days, truncated toward zero.
  [[nodiscard]] std::int64_t num_days() const;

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

// Why chrono 0.4.45 refused a text as a timestamp: the kinds of its `ParseError` that its RFC 3339
// parsers give.
enum class TimeParseError : std::uint8_t { OutOfRange, Impossible, Invalid, TooShort, TooLong };

// `ParseError`'s Display, such as `premature end of input`.
std::string_view to_string(TimeParseError error);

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

  // `DateTime::from_timestamp(secs, 0)`: nullopt outside chrono's range.
  static std::optional<Timestamp> from_timestamp(std::int64_t secs);

  // Whole seconds since the epoch; a leap second reads as the second it extends.
  [[nodiscard]] std::int64_t timestamp() const;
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
  friend std::expected<Timestamp, TimeParseError> try_parse_rfc3339(std::string_view text);
  friend std::expected<Timestamp, TimeParseError> parse_rfc3339_strict(std::string_view text);

  constexpr Timestamp(std::int32_t days, std::uint32_t secs, std::uint32_t frac)
      : days_(days), secs_(secs), frac_(frac) {}

  [[nodiscard]] std::optional<Timestamp> checked_add_signed(Duration rhs) const;
  [[nodiscard]] std::optional<Timestamp> checked_sub_signed(Duration rhs) const;
  [[nodiscard]] Duration signed_duration_since(Timestamp rhs) const;

  std::int32_t days_ = 0;  // since 1970-01-01
  std::uint32_t secs_ = 0; // of the day
  std::uint32_t frac_ = 0; // nanoseconds
};

// chrono's `NaiveDate`: a proleptic Gregorian date from -262143-01-01 to +262142-12-31. Default:
// 1970-01-01, as chrono's `Default`.
class NaiveDate {
public:
  constexpr NaiveDate() = default;

  // nullopt for a date chrono rejects.
  static std::optional<NaiveDate> from_ymd_opt(std::int32_t year, std::uint32_t month,
                                               std::uint32_t day);
  // The date `days` after 1970-01-01; nullopt outside the range.
  static std::optional<NaiveDate> from_epoch_days(std::int32_t days);

  [[nodiscard]] std::int32_t to_epoch_days() const;
  [[nodiscard]] std::int32_t year() const;
  // 1 to 12.
  [[nodiscard]] std::uint32_t month() const;
  // 1 to 31.
  [[nodiscard]] std::uint32_t day() const;

  // `checked_add_days(Days::new(days))` and `checked_sub_days`: nullopt when the result leaves
  // the range.
  [[nodiscard]] std::optional<NaiveDate> checked_add_days(std::uint64_t days) const;
  [[nodiscard]] std::optional<NaiveDate> checked_sub_days(std::uint64_t days) const;

  // Whole days from `rhs` to this date.
  [[nodiscard]] Duration signed_duration_since(NaiveDate rhs) const;

  // chrono's Display, `%Y-%m-%d`: years outside 0000 to 9999 carry a sign.
  [[nodiscard]] std::string to_string() const;

  friend constexpr bool operator==(const NaiveDate&, const NaiveDate&) = default;
  friend constexpr auto operator<=>(const NaiveDate&, const NaiveDate&) = default;

private:
  constexpr explicit NaiveDate(std::int32_t days) : days_(days) {}

  std::int32_t days_ = 0; // since 1970-01-01
};

// The current instant: chrono's `Utc::now()`, never a leap second.
Timestamp utc_now();

// UTC, with a `Z` offset and a fraction of 3, 6 or 9 digits when the nanoseconds are not zero:
// the shortest of those that is exact. chrono's `SecondsFormat::AutoSi`. Years outside 0000 to
// 9999 carry a sign; a leap second prints as second 60.
std::string format_rfc3339(Timestamp value);

// Reads the relaxed RFC 3339 form chrono's `DateTime<Utc>::from_str` reads (which serde's
// `DateTime<Utc>` goes through), and converts the offset to UTC. An instant outside chrono's range
// is an error too.
std::expected<Timestamp, TimeParseError> try_parse_rfc3339(std::string_view text);
// `try_parse_rfc3339`, without why it refused.
std::optional<Timestamp> parse_rfc3339(std::string_view text);

// `DateTime::parse_from_rfc3339`, converted to UTC: four-digit years, two-digit fields, a colon in
// the offset, and no white space but one space where the `T` may stand.
std::expected<Timestamp, TimeParseError> parse_rfc3339_strict(std::string_view text);

// A timestamp travels as its RFC 3339 string.
void to_json(Json& j, const Timestamp& value);
void from_json(const Json& j, Timestamp& value);

} // namespace eros::core
