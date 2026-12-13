// SPDX-License-Identifier: MIT
#include "eros/core/time.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace eros::core {

namespace {

constexpr std::int64_t kNanosPerSecond = 1'000'000'000;
constexpr std::int64_t kSecondsPerDay = 86'400;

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

constexpr bool is_digit(char c) { return c >= '0' && c <= '9'; }

// The size in bytes of the white space character `text` starts with, or 0: Rust's
// `char::is_whitespace`, which is Unicode's White_Space property.
std::size_t whitespace_size(std::string_view text) {
  const auto byte = [&](std::size_t index) -> unsigned {
    return index < text.size() ? static_cast<unsigned char>(text[index]) : 0U;
  };
  const unsigned first = byte(0);
  if ((first >= 0x09 && first <= 0x0D) || first == 0x20) {
    return 1;
  }
  if (first == 0xC2 && (byte(1) == 0x85 || byte(1) == 0xA0)) {
    return 2;
  }
  if (first == 0xE1 && byte(1) == 0x9A && byte(2) == 0x80) {
    return 3;
  }
  if (first == 0xE2 && byte(1) == 0x80 &&
      ((byte(2) >= 0x80 && byte(2) <= 0x8A) || byte(2) == 0xA8 || byte(2) == 0xA9 ||
       byte(2) == 0xAF)) {
    return 3;
  }
  if (first == 0xE2 && byte(1) == 0x81 && byte(2) == 0x9F) {
    return 3;
  }
  if (first == 0xE3 && byte(1) == 0x80 && byte(2) == 0x80) {
    return 3;
  }
  return 0;
}

// Reads text the way chrono's relaxed RFC 3339 parser does. Each method consumes what it matches
// and returns false at the first mismatch.
class Cursor {
public:
  explicit Cursor(std::string_view text) : rest_(text) {}

  // The signed year: with a sign any number of digits, without one up to four.
  bool year(std::int32_t& out) {
    skip_space();
    std::optional<std::int64_t> value;
    if (rest_.starts_with('-') || rest_.starts_with('+')) {
      const bool negative = rest_.front() == '-';
      rest_.remove_prefix(1);
      value = digits(1, std::numeric_limits<std::size_t>::max());
      if (value && negative) {
        value = -*value;
      }
    } else {
      value = digits(1, 4);
    }
    if (!value || *value < std::numeric_limits<std::int32_t>::min() ||
        *value > std::numeric_limits<std::int32_t>::max()) {
      return false;
    }
    out = static_cast<std::int32_t>(*value);
    return true;
  }

  // A number of one or two digits within [low, high].
  bool field(std::int32_t& out, std::int32_t low, std::int32_t high) {
    skip_space();
    const auto value = digits(1, 2);
    if (!value || *value < low || *value > high) {
      return false;
    }
    out = static_cast<std::int32_t>(*value);
    return true;
  }

  // White space, then the character `c`.
  bool separator(char c) {
    skip_space();
    if (!rest_.starts_with(c)) {
      return false;
    }
    rest_.remove_prefix(1);
    return true;
  }

  // Between date and time: one `T`, `t` or space.
  bool date_time_separator() {
    if (!rest_.starts_with('T') && !rest_.starts_with('t') && !rest_.starts_with(' ')) {
      return false;
    }
    rest_.remove_prefix(1);
    return true;
  }

  // An optional `.` and one or more digits; digits beyond the ninth are dropped.
  bool fraction(std::int32_t& nanoseconds) {
    if (!rest_.starts_with('.')) {
      return true;
    }
    rest_.remove_prefix(1);
    const std::size_t before = rest_.size();
    const auto value = digits(1, 9);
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

  // `UTC`, `Z` or `z`, or a sign with hours and minutes; the colon between them is optional.
  bool offset(std::int32_t& seconds) {
    skip_space();
    if (rest_.size() >= 3 && ascii_equal_ignore_case(rest_.substr(0, 3), "UTC")) {
      rest_.remove_prefix(3);
      seconds = 0;
      return true;
    }
    if (rest_.starts_with('Z') || rest_.starts_with('z')) {
      rest_.remove_prefix(1);
      seconds = 0;
      return true;
    }
    // U+2212 MINUS SIGN is the second spelling of a negative sign.
    constexpr std::string_view kMinusSign = "\xE2\x88\x92";
    bool negative = false;
    if (rest_.starts_with('+')) {
      rest_.remove_prefix(1);
    } else if (rest_.starts_with('-')) {
      negative = true;
      rest_.remove_prefix(1);
    } else if (rest_.starts_with(kMinusSign)) {
      negative = true;
      rest_.remove_prefix(kMinusSign.size());
    } else {
      return false;
    }
    const auto hours = two_digits('9');
    if (!hours) {
      return false;
    }
    skip_colons_and_space();
    const auto minutes = two_digits('5');
    if (!minutes) {
      return false;
    }
    const std::int32_t magnitude = (*hours * 3600) + (*minutes * 60);
    seconds = negative ? -magnitude : magnitude;
    return true;
  }

  // Only white space is left.
  bool at_end() {
    skip_space();
    return rest_.empty();
  }

private:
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

  // Between `min_digits` and `max_digits` ASCII digits as a non-negative number. More digits
  // than `max_digits` are left in place; a value beyond int64 fails.
  std::optional<std::int64_t> digits(std::size_t min_digits, std::size_t max_digits) {
    if (rest_.size() < min_digits) {
      return std::nullopt;
    }
    std::int64_t value = 0;
    std::size_t used = 0;
    for (; used < max_digits && used < rest_.size() && is_digit(rest_[used]); ++used) {
      const std::int64_t digit = rest_[used] - '0';
      if (value > (std::numeric_limits<std::int64_t>::max() - digit) / 10) {
        return std::nullopt;
      }
      value = (value * 10) + digit;
    }
    if (used < min_digits) {
      return std::nullopt;
    }
    rest_.remove_prefix(used);
    return value;
  }

  // Two ASCII digits whose first is at most `max_tens`.
  std::optional<std::int32_t> two_digits(char max_tens) {
    if (rest_.size() < 2 || rest_[0] < '0' || rest_[0] > max_tens || !is_digit(rest_[1])) {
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

std::optional<Fields> scan_fields(std::string_view text) {
  Cursor in{text};
  Fields f;
  const bool ok = in.year(f.year) && in.separator('-') && in.field(f.month, 1, 12) &&
                  in.separator('-') && in.field(f.day, 1, 31) && in.date_time_separator() &&
                  in.field(f.hour, 0, 23) && in.separator(':') && in.field(f.minute, 0, 59) &&
                  in.separator(':') && in.field(f.second, 0, 60) && in.fraction(f.nanosecond) &&
                  in.offset(f.offset) && in.at_end();
  if (!ok) {
    return std::nullopt;
  }
  return f;
}

// `seconds` * 1e9 + `nanoseconds` when that fits in int64, `nanoseconds` below a second.
std::optional<std::int64_t> total_nanoseconds(std::int64_t seconds, std::int64_t nanoseconds) {
  constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
  constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();
  constexpr std::int64_t kMaxSeconds = kMax / kNanosPerSecond;
  if (seconds >= 0) {
    if (seconds > kMaxSeconds) {
      return std::nullopt;
    }
    const std::int64_t whole = seconds * kNanosPerSecond;
    if (nanoseconds > kMax - whole) {
      return std::nullopt;
    }
    return whole + nanoseconds;
  }
  // The span's lower end has a whole-second part just beyond int64, so one second moves from
  // the seconds to the fraction and every partial sum stays in range.
  if (seconds < -kMaxSeconds - 1) {
    return std::nullopt;
  }
  const std::int64_t whole = (seconds + 1) * kNanosPerSecond;
  const std::int64_t fraction = nanoseconds - kNanosPerSecond;
  if (fraction < kMin - whole) {
    return std::nullopt;
  }
  return whole + fraction;
}

std::optional<Timestamp> to_timestamp(const Fields& f) {
  using namespace std::chrono;
  // chrono's FixedOffset is under a day either side of UTC.
  if (f.offset <= -kSecondsPerDay || f.offset >= kSecondsPerDay) {
    return std::nullopt;
  }
  // The nanosecond clock spans 1677 to 2262; the bound keeps the calendar arithmetic small.
  if (f.year < 1600 || f.year > 2400) {
    return std::nullopt;
  }
  const year_month_day date{year{f.year}, month{static_cast<unsigned>(f.month)},
                            day{static_cast<unsigned>(f.day)}};
  if (!date.ok()) {
    return std::nullopt;
  }
  // The 60th second of a minute is the first of the next.
  const std::int64_t day_seconds =
      std::int64_t{sys_days{date}.time_since_epoch().count()} * kSecondsPerDay;
  const std::int64_t unix_seconds = day_seconds + (std::int64_t{f.hour} * 3600) +
                                    (std::int64_t{f.minute} * 60) + f.second - f.offset;
  const auto total = total_nanoseconds(unix_seconds, f.nanosecond);
  if (!total) {
    return std::nullopt;
  }
  return Timestamp{Duration{*total}};
}

} // namespace

std::string format_rfc3339(Timestamp value) {
  using namespace std::chrono;
  const auto [whole_seconds, nanoseconds] =
      floor_divmod(value.time_since_epoch().count(), kNanosPerSecond);
  const auto [day_count, second_of_day] = floor_divmod(whole_seconds, kSecondsPerDay);
  const year_month_day date{sys_days{days{static_cast<int>(day_count)}}};
  std::string text =
      std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}", static_cast<int>(date.year()),
                  static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()),
                  second_of_day / 3600, (second_of_day / 60) % 60, second_of_day % 60);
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

Timestamp utc_now() {
  return std::chrono::time_point_cast<Duration>(std::chrono::system_clock::now());
}

std::optional<Timestamp> parse_rfc3339(std::string_view text) {
  const auto fields = scan_fields(text);
  if (!fields) {
    return std::nullopt;
  }
  return to_timestamp(*fields);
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
