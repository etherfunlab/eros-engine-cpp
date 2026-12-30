// SPDX-License-Identifier: MIT
#include "eros/core/time.hpp"

#include "eros/core/text.hpp"
#include "time_internal.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace eros::core {

namespace {

constexpr std::int64_t kNanosPerSecond = 1'000'000'000;
constexpr std::int64_t kSecondsPerDay = 86'400;

// chrono's `NaiveDate` range.
constexpr std::int64_t MIN_YEAR = -262'143;
constexpr std::int64_t MAX_YEAR = 262'142;

// Days from 1970-01-01 to a proleptic Gregorian date (Howard Hinnant's `days_from_civil`).
constexpr std::int64_t days_from_civil(std::int64_t year, std::uint32_t month, std::uint32_t day) {
  const std::int64_t y = month <= 2 ? year - 1 : year;
  const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
  const auto yoe = static_cast<std::uint32_t>(y - (era * 400));
  const std::uint32_t doy = ((((153 * (month > 2 ? month - 3 : month + 9)) + 2) / 5) + day) - 1;
  const std::uint32_t doe = (yoe * 365) + (yoe / 4) - (yoe / 100) + doy;
  return (era * 146'097) + std::int64_t{doe} - 719'468;
}

constexpr std::int64_t MIN_DAYS = days_from_civil(MIN_YEAR, 1, 1);
constexpr std::int64_t MAX_DAYS = days_from_civil(MAX_YEAR, 12, 31);

// `NaiveDate::from_ymd_opt`, as days since the epoch.
std::optional<std::int64_t> date_days(std::int64_t year, std::uint32_t month, std::uint32_t day) {
  constexpr std::array<std::uint32_t, 12> kMonthDays{
      31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31,
  };
  if (year < MIN_YEAR || year > MAX_YEAR || month < 1 || month > 12 || day < 1) {
    return std::nullopt;
  }
  const bool leap_year = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
  const std::uint32_t last = month == 2 && leap_year ? 29 : kMonthDays.at(month - 1);
  if (day > last) {
    return std::nullopt;
  }
  return days_from_civil(year, month, day);
}

// `TimeDelta`'s bounds: ±`i64::MAX` milliseconds.
constexpr std::int64_t MAX_SECS = std::numeric_limits<std::int64_t>::max() / 1000;
constexpr std::int32_t MAX_NANOS =
    static_cast<std::int32_t>(std::numeric_limits<std::int64_t>::max() % 1000) * 1'000'000;
constexpr std::int64_t MIN_SECS = -MAX_SECS - 1;
constexpr std::int32_t MIN_NANOS = static_cast<std::int32_t>(kNanosPerSecond) - MAX_NANOS;

// `TimeDelta::try_seconds(n * unit)`, `unit` > 0: nullopt when the product leaves int64 (Rust's
// `checked_mul`) or the duration leaves the range.
std::optional<std::int64_t> whole_seconds(std::int64_t n, std::int64_t unit) {
  if (n > MAX_SECS / unit || n < -MAX_SECS / unit) {
    return std::nullopt;
  }
  return n * unit;
}

constexpr bool is_digit(char c) { return c >= '0' && c <= '9'; }

// The size in bytes of the white space character `text` starts with, or 0: Rust's
// `char::is_whitespace`. A sequence cut off by the end of `text` is not a character.
std::size_t whitespace_size(std::string_view text) {
  std::size_t width = 0;
  const char32_t c = next_char(text, width);
  return width <= text.size() && is_whitespace(c) ? width : 0;
}

// Reads text the way chrono's RFC 3339 parsers do. Each method consumes what it matches, and
// returns false at the first mismatch, whose kind `error` then gives.
class Cursor {
public:
  explicit Cursor(std::string_view text) : rest_(text) {}

  [[nodiscard]] TimeParseError error() const { return error_; }

  // The signed year: with a sign any number of digits, without one up to four.
  bool year(std::int32_t& out) {
    skip_space();
    std::optional<std::int64_t> value;
    if (rest_.starts_with('-') || rest_.starts_with('+')) {
      const bool negative = rest_.front() == '-';
      rest_.remove_prefix(1);
      value = number(std::numeric_limits<std::size_t>::max());
      if (value && negative) {
        value = -*value;
      }
    } else {
      value = number(4);
    }
    if (!value) {
      return false;
    }
    if (*value < std::numeric_limits<std::int32_t>::min() ||
        *value > std::numeric_limits<std::int32_t>::max()) {
      return fail(TimeParseError::OutOfRange);
    }
    out = static_cast<std::int32_t>(*value);
    return true;
  }

  // A number of one or two digits within [low, high].
  bool field(std::int32_t& out, std::int32_t low, std::int32_t high) {
    skip_space();
    const auto value = number(2);
    if (!value) {
      return false;
    }
    if (*value < low || *value > high) {
      return fail(TimeParseError::OutOfRange);
    }
    out = static_cast<std::int32_t>(*value);
    return true;
  }

  // White space, then the character `c`.
  bool separator(char c) {
    skip_space();
    return literal(c);
  }

  // The character `c`.
  bool literal(char c) {
    if (!rest_.starts_with(c)) {
      return fail(rest_.empty() ? TimeParseError::TooShort : TimeParseError::Invalid);
    }
    rest_.remove_prefix(1);
    return true;
  }

  // Between date and time: one `T`, `t` or space.
  bool date_time_separator() {
    if (rest_.starts_with('t') || rest_.starts_with(' ')) {
      rest_.remove_prefix(1);
      return true;
    }
    return literal('T');
  }

  // An optional `.` and one or more digits; digits beyond the ninth are dropped.
  bool fraction(std::int32_t& nanoseconds) {
    if (!rest_.starts_with('.')) {
      return true;
    }
    rest_.remove_prefix(1);
    const std::size_t before = rest_.size();
    const auto value = number(9);
    if (!value) {
      return false;
    }
    std::int64_t scaled = *value;
    for (std::size_t used = before - rest_.size(); used < 9; ++used) {
      scaled *= 10;
    }
    nanoseconds = static_cast<std::int32_t>(scaled);
    while (!rest_.empty() && is_digit(rest_.front())) {
      rest_.remove_prefix(1);
    }
    return true;
  }

  // White space, then `UTC` or an offset whose colon is optional.
  bool relaxed_offset(std::int32_t& seconds) {
    skip_space();
    if (rest_.size() >= 3 && ascii_equal_ignore_case(rest_.substr(0, 3), "UTC")) {
      rest_.remove_prefix(3);
      seconds = 0;
      return true;
    }
    return offset(seconds, false);
  }

  // `Z` or `z`, or a sign with hours and minutes, one colon between them when `strict`, else any
  // number of colons and white space.
  bool offset(std::int32_t& seconds, bool strict) {
    if (rest_.starts_with('Z') || rest_.starts_with('z')) {
      rest_.remove_prefix(1);
      seconds = 0;
      return true;
    }
    // U+2212 MINUS SIGN is the second spelling of a negative sign.
    constexpr std::string_view kMinusSign = "\xE2\x88\x92";
    bool negative = true;
    if (rest_.starts_with(kMinusSign)) {
      rest_.remove_prefix(kMinusSign.size());
    } else if (rest_.starts_with('-')) {
      rest_.remove_prefix(1);
    } else if (literal('+')) {
      negative = false;
    } else {
      return false;
    }
    const auto hours = two_digits();
    if (!hours) {
      return false;
    }
    if (strict) {
      if (!literal(':')) {
        return false;
      }
    } else {
      skip_colons_and_space();
    }
    const auto minutes = two_digits();
    if (!minutes) {
      return false;
    }
    if (*minutes > 59) {
      return fail(TimeParseError::OutOfRange);
    }
    const std::int32_t magnitude = (*hours * 3600) + (*minutes * 60);
    seconds = negative ? -magnitude : magnitude;
    return true;
  }

  // Only white space is left.
  bool only_space_left() {
    skip_space();
    return at_end();
  }

  // Nothing is left.
  bool at_end() { return rest_.empty() || fail(TimeParseError::TooLong); }

private:
  bool fail(TimeParseError error) {
    error_ = error;
    return false;
  }

  void skip_space() {
    while (const std::size_t size = whitespace_size(rest_)) {
      rest_.remove_prefix(size);
    }
  }

  void skip_colons_and_space() {
    while (true) {
      if (rest_.starts_with(':')) {
        rest_.remove_prefix(1);
        continue;
      }
      const std::size_t size = whitespace_size(rest_);
      if (size == 0) {
        return;
      }
      rest_.remove_prefix(size);
    }
  }

  // chrono's `scan::number`: one to `max_digits` ASCII digits. More digits are left in place; a
  // value beyond int64 is out of range.
  std::optional<std::int64_t> number(std::size_t max_digits) {
    std::int64_t value = 0;
    std::size_t used = 0;
    for (; used < max_digits && used < rest_.size() && is_digit(rest_[used]); ++used) {
      const std::int64_t digit = rest_[used] - '0';
      if (value > (std::numeric_limits<std::int64_t>::max() - digit) / 10) {
        fail(TimeParseError::OutOfRange);
        return std::nullopt;
      }
      value = (value * 10) + digit;
    }
    if (used == 0) {
      fail(rest_.empty() ? TimeParseError::TooShort : TimeParseError::Invalid);
      return std::nullopt;
    }
    rest_.remove_prefix(used);
    return value;
  }

  // Exactly two ASCII digits.
  std::optional<std::int32_t> two_digits() {
    if (rest_.size() < 2) {
      fail(TimeParseError::TooShort);
      return std::nullopt;
    }
    if (!is_digit(rest_[0]) || !is_digit(rest_[1])) {
      fail(TimeParseError::Invalid);
      return std::nullopt;
    }
    const std::int32_t value = ((rest_[0] - '0') * 10) + (rest_[1] - '0');
    rest_.remove_prefix(2);
    return value;
  }

  static bool ascii_equal_ignore_case(std::string_view text, std::string_view upper) {
    if (text.size() != upper.size()) {
      return false;
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
      const char c = text[i];
      if ((c >= 'a' && c <= 'z' ? c - ('a' - 'A') : c) != upper[i]) {
        return false;
      }
    }
    return true;
  }

  std::string_view rest_;
  TimeParseError error_ = TimeParseError::Invalid;
};

struct Fields {
  std::int32_t year = 0;
  std::int32_t month = 0;
  std::int32_t day = 0;
  std::int32_t hour = 0;
  std::int32_t minute = 0;
  std::int32_t second = 0; // 60 for a leap second
  std::int32_t nanosecond = 0;
  std::int32_t offset = 0; // seconds east of UTC
};

// chrono's `parse_rfc3339_relaxed`.
std::expected<Fields, TimeParseError> scan_relaxed(std::string_view text) {
  Cursor in{text};
  Fields f;
  const bool ok = in.year(f.year) && in.separator('-') && in.field(f.month, 1, 12) &&
                  in.separator('-') && in.field(f.day, 1, 31) && in.date_time_separator() &&
                  in.field(f.hour, 0, 23) && in.separator(':') && in.field(f.minute, 0, 59) &&
                  in.separator(':') && in.field(f.second, 0, 60) && in.fraction(f.nanosecond) &&
                  in.relaxed_offset(f.offset) && in.only_space_left();
  if (!ok) {
    return std::unexpected(in.error());
  }
  return f;
}

// chrono's `parse_rfc3339`: the date and time at fixed places, the date checked before what comes
// after it, the time only once the fraction is read.
std::expected<Fields, TimeParseError> scan_strict(std::string_view text) {
  constexpr std::string_view kShape = "dddd-dd-ddTdd:dd:dd";
  if (text.size() < kShape.size()) {
    return std::unexpected(TimeParseError::TooShort);
  }
  const auto number = [text](std::size_t at, std::size_t count) {
    std::int32_t value = 0;
    for (const char c : text.substr(at, count)) {
      value = (value * 10) + (c - '0');
    }
    return value;
  };
  constexpr std::size_t kDateSize = 10;
  Fields f;
  for (std::size_t i = 0; i < kShape.size(); ++i) {
    if (i == kDateSize) {
      f.year = number(0, 4);
      f.month = number(5, 2);
      f.day = number(8, 2);
      if (!date_days(f.year, static_cast<std::uint32_t>(f.month),
                     static_cast<std::uint32_t>(f.day))) {
        return std::unexpected(TimeParseError::OutOfRange);
      }
    }
    const char c = text[i];
    bool matches = c == kShape[i];
    if (kShape[i] == 'd') {
      matches = is_digit(c);
    } else if (kShape[i] == 'T') {
      matches = c == 'T' || c == 't' || c == ' ';
    }
    if (!matches) {
      return std::unexpected(TimeParseError::Invalid);
    }
  }
  f.hour = number(11, 2);
  f.minute = number(14, 2);
  f.second = number(17, 2);
  Cursor in{text.substr(kShape.size())};
  if (!in.fraction(f.nanosecond)) {
    return std::unexpected(in.error());
  }
  if (f.hour > 23 || f.minute > 59 || f.second > 60) {
    return std::unexpected(TimeParseError::OutOfRange);
  }
  if (!in.offset(f.offset, true) || !in.at_end()) {
    return std::unexpected(in.error());
  }
  return f;
}

struct Parts {
  std::int32_t days;
  std::uint32_t secs;
  std::uint32_t frac;
};

// chrono's `Parsed::to_datetime` followed by the conversion to UTC: the local date and time, a
// leap second kept as nanoseconds past second 59, then the offset taken off.
std::expected<Parts, TimeParseError> to_parts(const Fields& f) {
  const auto local_days =
      date_days(f.year, static_cast<std::uint32_t>(f.month), static_cast<std::uint32_t>(f.day));
  // chrono's FixedOffset is under a day either side of UTC.
  if (!local_days || f.offset <= -kSecondsPerDay || f.offset >= kSecondsPerDay) {
    return std::unexpected(TimeParseError::OutOfRange);
  }
  const bool leap = f.second == 60;
  const std::int64_t local_secs =
      (std::int64_t{f.hour} * 3600) + (std::int64_t{f.minute} * 60) + (leap ? 59 : f.second);
  const std::int64_t frac = f.nanosecond + (leap ? kNanosPerSecond : 0);
  // The offset moves the date by at most a day, which must stay in chrono's range.
  const auto [day_shift, secs] = floor_divmod(local_secs - f.offset, kSecondsPerDay);
  const std::int64_t days = *local_days + day_shift;
  if (days < MIN_DAYS || days > MAX_DAYS) {
    return std::unexpected(TimeParseError::Impossible);
  }
  return Parts{
      .days = static_cast<std::int32_t>(days),
      .secs = static_cast<std::uint32_t>(secs),
      .frac = static_cast<std::uint32_t>(frac),
  };
}

} // namespace

std::optional<Duration> Duration::try_new(std::int64_t secs, std::int32_t nanos) {
  if (secs < MIN_SECS || secs > MAX_SECS || nanos < 0 || nanos >= kNanosPerSecond ||
      (secs == MAX_SECS && nanos > MAX_NANOS) || (secs == MIN_SECS && nanos < MIN_NANOS)) {
    return std::nullopt;
  }
  return Duration{secs, nanos};
}

Duration Duration::days(std::int64_t days) {
  const auto secs = whole_seconds(days, kSecondsPerDay);
  if (!secs) {
    throw std::logic_error("TimeDelta::days out of bounds");
  }
  return Duration{*secs, 0};
}

Duration Duration::hours(std::int64_t hours) {
  const auto secs = whole_seconds(hours, 3600);
  if (!secs) {
    throw std::logic_error("TimeDelta::hours out of bounds");
  }
  return Duration{*secs, 0};
}

Duration Duration::minutes(std::int64_t minutes) {
  const auto secs = whole_seconds(minutes, 60);
  if (!secs) {
    throw std::logic_error("TimeDelta::minutes out of bounds");
  }
  return Duration{*secs, 0};
}

Duration Duration::seconds(std::int64_t seconds) {
  const auto secs = whole_seconds(seconds, 1);
  if (!secs) {
    throw std::logic_error("TimeDelta::seconds out of bounds");
  }
  return Duration{*secs, 0};
}

Duration Duration::microseconds(std::int64_t microseconds) {
  const auto [secs, micros] = floor_divmod(microseconds, 1'000'000);
  return Duration{secs, static_cast<std::int32_t>(micros * 1000)};
}

std::int64_t Duration::num_days() const { return num_seconds() / kSecondsPerDay; }

std::int64_t Duration::num_minutes() const { return num_seconds() / 60; }

std::optional<std::int64_t> Duration::num_microseconds() const {
  constexpr std::int64_t kMicrosPerSecond = 1'000'000;
  std::int64_t secs_part = 0;
  std::int64_t micros = 0;
  if (__builtin_mul_overflow(num_seconds(), kMicrosPerSecond, &secs_part) ||
      __builtin_add_overflow(secs_part, std::int64_t{subsec_nanos() / 1000}, &micros)) {
    return std::nullopt;
  }
  return micros;
}

std::int64_t Duration::num_seconds() const { return secs_ < 0 && nanos_ > 0 ? secs_ + 1 : secs_; }

std::int32_t Duration::subsec_nanos() const {
  return secs_ < 0 && nanos_ > 0 ? nanos_ - static_cast<std::int32_t>(kNanosPerSecond) : nanos_;
}

Duration Duration::neg() const {
  if (nanos_ == 0) {
    return Duration{-secs_, 0};
  }
  return Duration{-secs_ - 1, static_cast<std::int32_t>(kNanosPerSecond) - nanos_};
}

std::optional<Timestamp> Timestamp::with_ymd_and_hms(std::int32_t year, std::uint32_t month,
                                                     std::uint32_t day, std::uint32_t hour,
                                                     std::uint32_t min, std::uint32_t sec) {
  const auto days = date_days(year, month, day);
  if (!days || hour >= 24 || min >= 60 || sec >= 60) {
    return std::nullopt;
  }
  return Timestamp{static_cast<std::int32_t>(*days), (hour * 3600) + (min * 60) + sec, 0};
}

std::optional<Timestamp> Timestamp::from_timestamp(std::int64_t secs) {
  const auto [days, secs_in_day] = floor_divmod(secs, kSecondsPerDay);
  if (days < MIN_DAYS || days > MAX_DAYS) {
    return std::nullopt;
  }
  return Timestamp{static_cast<std::int32_t>(days), static_cast<std::uint32_t>(secs_in_day), 0};
}

std::int64_t Timestamp::timestamp() const { return (std::int64_t{days_} * kSecondsPerDay) + secs_; }

std::int64_t Timestamp::timestamp_micros() const {
  return (timestamp() * 1'000'000) + (frac_ / 1000);
}

std::uint32_t Timestamp::month() const { return civil_from_days(days_).month; }

// `NaiveDateTime::checked_add_signed`: `NaiveTime::overflowing_add_signed`, then the whole days
// it carries added to the date.
std::optional<Timestamp> Timestamp::checked_add_signed(Duration rhs) const {
  std::int64_t secs = secs_;
  std::int64_t frac = frac_;
  const std::int64_t secs_to_add = rhs.num_seconds();
  const std::int64_t frac_to_add = rhs.subsec_nanos();
  // A leap second that `rhs` leaves becomes the second after it; one that `rhs` stays in, by
  // adding a fraction only, is kept.
  if (frac >= kNanosPerSecond) {
    if (secs_to_add > 0 || (frac_to_add > 0 && frac >= (2 * kNanosPerSecond) - frac_to_add)) {
      frac -= kNanosPerSecond;
    } else if (secs_to_add < 0) {
      frac -= kNanosPerSecond;
      secs += 1;
    } else {
      return Timestamp{days_, secs_, static_cast<std::uint32_t>(frac + frac_to_add)};
    }
  }
  secs += secs_to_add;
  frac += frac_to_add;
  if (frac < 0) {
    frac += kNanosPerSecond;
    secs -= 1;
  } else if (frac >= kNanosPerSecond) {
    frac -= kNanosPerSecond;
    secs += 1;
  }
  // chrono also rejects a carry beyond `TimeDelta` or beyond `i32` days; both lie far past its
  // dates, so the range check covers them.
  const auto [day_shift, secs_in_day] = floor_divmod(secs, kSecondsPerDay);
  const std::int64_t days = days_ + day_shift;
  if (days < MIN_DAYS || days > MAX_DAYS) {
    return std::nullopt;
  }
  return Timestamp{static_cast<std::int32_t>(days), static_cast<std::uint32_t>(secs_in_day),
                   static_cast<std::uint32_t>(frac)};
}

// `NaiveDateTime::signed_duration_since`: the days between the dates, plus the time between the
// times of day. A leap second in either operand counts as a second of its own only when the other
// operand's time of day falls in a later second; the dates play no part in that.
Duration Timestamp::signed_duration_since(Timestamp rhs) const {
  const std::int64_t date_secs = (std::int64_t{days_} - rhs.days_) * kSecondsPerDay;
  std::int64_t secs = std::int64_t{secs_} - rhs.secs_;
  const std::int64_t frac = std::int64_t{frac_} - rhs.frac_;
  if (secs_ > rhs.secs_ && rhs.frac_ >= kNanosPerSecond) {
    secs += 1;
  } else if (secs_ < rhs.secs_ && frac_ >= kNanosPerSecond) {
    secs -= 1;
  }
  const auto [secs_from_frac, nanos] = floor_divmod(frac, kNanosPerSecond);
  const auto total =
      Duration::try_new(date_secs + secs + secs_from_frac, static_cast<std::int32_t>(nanos));
  if (!total) {
    throw std::logic_error("always in range");
  }
  return *total;
}

Timestamp operator+(Timestamp lhs, Duration rhs) {
  const auto sum = lhs.checked_add_signed(rhs);
  if (!sum) {
    throw std::logic_error("`DateTime + TimeDelta` overflowed");
  }
  return *sum;
}

// `NaiveDateTime::checked_sub_signed`: `NaiveTime::overflowing_sub_signed` adds the negated
// duration.
std::optional<Timestamp> Timestamp::checked_sub_signed(Duration rhs) const {
  return checked_add_signed(rhs.neg());
}

Timestamp operator-(Timestamp lhs, Duration rhs) {
  const auto difference = lhs.checked_sub_signed(rhs);
  if (!difference) {
    throw std::logic_error("`DateTime - TimeDelta` overflowed");
  }
  return *difference;
}

Duration operator-(Timestamp lhs, Timestamp rhs) { return lhs.signed_duration_since(rhs); }

std::string format_rfc3339(Timestamp value) {
  const auto [year, month, day] = civil_from_days(value.days_);
  std::string text =
      year >= 0 && year <= 9999 ? std::format("{:04}", year) : std::format("{:+05}", year);
  std::uint32_t second = value.secs_ % 60;
  std::uint32_t nanoseconds = value.frac_;
  if (nanoseconds >= kNanosPerSecond) {
    second += 1;
    nanoseconds -= kNanosPerSecond;
  }
  text += std::format("-{:02}-{:02}T{:02}:{:02}:{:02}", month, day, value.secs_ / 3600,
                      (value.secs_ / 60) % 60, second);
  if (nanoseconds != 0) {
    if (nanoseconds % 1'000'000 == 0) {
      text += std::format(".{:03}", nanoseconds / 1'000'000);
    } else if (nanoseconds % 1'000 == 0) {
      text += std::format(".{:06}", nanoseconds / 1'000);
    } else {
      text += std::format(".{:09}", nanoseconds);
    }
  }
  text += 'Z';
  return text;
}

std::optional<NaiveDate> NaiveDate::from_ymd_opt(std::int32_t year, std::uint32_t month,
                                                 std::uint32_t day) {
  const auto days = date_days(year, month, day);
  if (!days) {
    return std::nullopt;
  }
  return NaiveDate{static_cast<std::int32_t>(*days)};
}

std::optional<NaiveDate> NaiveDate::from_epoch_days(std::int32_t days) {
  if (days < MIN_DAYS || days > MAX_DAYS) {
    return std::nullopt;
  }
  return NaiveDate{days};
}

std::int32_t NaiveDate::to_epoch_days() const { return days_; }

std::int32_t NaiveDate::year() const {
  return static_cast<std::int32_t>(civil_from_days(days_).year);
}

std::uint32_t NaiveDate::month() const { return civil_from_days(days_).month; }

std::uint32_t NaiveDate::day() const { return civil_from_days(days_).day; }

// chrono refuses more than `i32::MAX` days before it looks at the range.
std::optional<NaiveDate> NaiveDate::checked_add_days(std::uint64_t days) const {
  if (days > std::numeric_limits<std::int32_t>::max()) {
    return std::nullopt;
  }
  const std::int64_t sum = std::int64_t{days_} + static_cast<std::int64_t>(days);
  if (sum > MAX_DAYS) {
    return std::nullopt;
  }
  return NaiveDate{static_cast<std::int32_t>(sum)};
}

std::optional<NaiveDate> NaiveDate::checked_sub_days(std::uint64_t days) const {
  if (days > std::numeric_limits<std::int32_t>::max()) {
    return std::nullopt;
  }
  const std::int64_t difference = std::int64_t{days_} - static_cast<std::int64_t>(days);
  if (difference < MIN_DAYS) {
    return std::nullopt;
  }
  return NaiveDate{static_cast<std::int32_t>(difference)};
}

Duration NaiveDate::signed_duration_since(NaiveDate rhs) const {
  return Duration::days(std::int64_t{days_} - rhs.days_);
}

std::string NaiveDate::to_string() const {
  const auto [year, month, day] = civil_from_days(days_);
  const std::string year_text =
      year >= 0 && year <= 9999 ? std::format("{:04}", year) : std::format("{:+05}", year);
  return std::format("{}-{:02}-{:02}", year_text, month, day);
}

Timestamp utc_now() {
  using namespace std::chrono;
  const auto since_epoch = system_clock::now().time_since_epoch();
  if (since_epoch < system_clock::duration::zero()) {
    throw std::logic_error("system time before Unix epoch");
  }
  const auto whole = floor<seconds>(since_epoch);
  const auto nanos = duration_cast<nanoseconds>(since_epoch - whole).count();
  const auto [days, secs] = floor_divmod(whole.count(), kSecondsPerDay);
  return Timestamp{static_cast<std::int32_t>(days), static_cast<std::uint32_t>(secs),
                   static_cast<std::uint32_t>(nanos)};
}

std::string_view to_string(TimeParseError error) {
  switch (error) {
  case TimeParseError::OutOfRange:
    return "input is out of range";
  case TimeParseError::Impossible:
    return "no possible date and time matching input";
  case TimeParseError::Invalid:
    return "input contains invalid characters";
  case TimeParseError::TooShort:
    return "premature end of input";
  case TimeParseError::TooLong:
    break;
  }
  return "trailing input";
}

std::expected<Timestamp, TimeParseError> try_parse_rfc3339(std::string_view text) {
  const auto parts = scan_relaxed(text).and_then(to_parts);
  if (!parts) {
    return std::unexpected(parts.error());
  }
  return Timestamp{parts->days, parts->secs, parts->frac};
}

std::optional<Timestamp> parse_rfc3339(std::string_view text) {
  const auto parsed = try_parse_rfc3339(text);
  return parsed ? std::optional{*parsed} : std::nullopt;
}

std::expected<Timestamp, TimeParseError> parse_rfc3339_strict(std::string_view text) {
  const auto parts = scan_strict(text).and_then(to_parts);
  if (!parts) {
    return std::unexpected(parts.error());
  }
  return Timestamp{parts->days, parts->secs, parts->frac};
}

void to_json(Json& j, const Timestamp& value) { j = format_rfc3339(value); }

void from_json(const Json& j, Timestamp& value) {
  const std::string& text = detail::string_value(j);
  const auto parsed = parse_rfc3339(text);
  if (!parsed) {
    detail::bad_value(j, "invalid timestamp `" + text + "`");
  }
  value = *parsed;
}

} // namespace eros::core
