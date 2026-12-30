// SPDX-License-Identifier: MIT
#include "cron.hpp"

#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace eros::server::cron {

namespace {

using Ordinals = std::set<std::uint32_t>;
using Name = std::pair<std::string_view, std::uint32_t>;

// One of the crate's `TimeUnitField`s: its least and greatest ordinal, and its names.
struct Unit {
  std::uint32_t min;
  std::uint32_t max;
  std::span<const Name> names;
};

constexpr auto kMonthNames = std::to_array<Name>({
    {"jan", 1},       {"january", 1},   {"feb", 2},       {"february", 2}, {"mar", 3},
    {"march", 3},     {"apr", 4},       {"april", 4},     {"may", 5},      {"jun", 6},
    {"june", 6},      {"jul", 7},       {"july", 7},      {"aug", 8},      {"august", 8},
    {"sep", 9},       {"september", 9}, {"oct", 10},      {"october", 10}, {"nov", 11},
    {"november", 11}, {"dec", 12},      {"december", 12},
});

constexpr auto kDayNames = std::to_array<Name>({
    {"sun", 1},
    {"sunday", 1},
    {"mon", 2},
    {"monday", 2},
    {"tue", 3},
    {"tues", 3},
    {"tuesday", 3},
    {"wed", 4},
    {"wednesday", 4},
    {"thu", 5},
    {"thurs", 5},
    {"thursday", 5},
    {"fri", 6},
    {"friday", 6},
    {"sat", 7},
    {"saturday", 7},
});

constexpr Unit kSeconds{.min = 0, .max = 59, .names = {}};
constexpr Unit kMinutes{.min = 0, .max = 59, .names = {}};
constexpr Unit kHours{.min = 0, .max = 23, .names = {}};
constexpr Unit kDaysOfMonth{.min = 1, .max = 31, .names = {}};
constexpr Unit kMonths{.min = 1, .max = 12, .names = kMonthNames};
constexpr Unit kDaysOfWeek{.min = 1, .max = 7, .names = kDayNames};
constexpr Unit kYears{.min = 1970, .max = 2100, .names = {}};

// The parsers below take what they read off `in`, and leave it as it was when they give none.
//
// The crate parses a field first and reads its specifiers as ordinals after. Doing both at once
// refuses the same expressions: a specifier out of range gives none, or a shorter one, and what is
// then left over begins with a `,`, `-`, `/` or a digit out of place, which starts no field.

// nom's `multispace0`.
void skip_space(std::string_view& in) {
  in.remove_prefix(std::min(in.find_first_not_of(" \t\r\n"), in.size()));
}

bool take(std::string_view& in, std::string_view tag) {
  if (!in.starts_with(tag)) {
    return false;
  }
  in.remove_prefix(tag.size());
  return true;
}

// The characters from the front of `in` for which `is` holds, at least one, and the white space
// around them.
template <class Is> std::optional<std::string_view> word(std::string_view& in, Is is) {
  std::string_view rest = in;
  skip_space(rest);
  const auto length = static_cast<std::size_t>(std::ranges::find_if_not(rest, is) - rest.begin());
  if (length == 0) {
    return std::nullopt;
  }
  const std::string_view taken = rest.substr(0, length);
  rest.remove_prefix(length);
  skip_space(rest);
  in = rest;
  return taken;
}

std::optional<std::uint32_t> ordinal(std::string_view& in) {
  std::string_view rest = in;
  const auto digits = word(rest, [](char c) { return c >= '0' && c <= '9'; });
  if (!digits) {
    return std::nullopt;
  }
  std::uint32_t value = 0;
  // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): the end is given beside it.
  if (std::from_chars(digits->data(), digits->data() + digits->size(), value).ec != std::errc{}) {
    return std::nullopt;
  }
  in = rest;
  return value;
}

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

// `ordinal_from_name`, of a name in any case.
std::optional<std::uint32_t> named(std::string_view& in, const Unit& unit) {
  std::string_view rest = in;
  const auto letters = word(rest, [](char c) { return lower(c) >= 'a' && lower(c) <= 'z'; });
  if (!letters) {
    return std::nullopt;
  }
  std::string name{*letters};
  std::ranges::transform(name, name.begin(), lower);
  const auto found = std::ranges::find(unit.names, name, &Name::first);
  if (found == unit.names.end()) {
    return std::nullopt;
  }
  in = rest;
  return found->second;
}

// What any `Specifier` stands for: the ordinals from `first` to `last`.
struct Specifier {
  std::uint32_t first;
  std::uint32_t last;
  bool point = false;
};

// Two of what `end` reads, joined by `-`.
template <class End> std::optional<Specifier> range(std::string_view& in, End end) {
  std::string_view rest = in;
  const auto first = end(rest);
  if (!first || !take(rest, "-")) {
    return std::nullopt;
  }
  const auto last = end(rest);
  if (!last) {
    return std::nullopt;
  }
  in = rest;
  return Specifier{.first = *first, .last = *last};
}

std::optional<Specifier> specifier(std::string_view& in, const Unit& unit, bool any) {
  if (take(in, "*") || (any && take(in, "?"))) {
    return Specifier{.first = unit.min, .last = unit.max};
  }
  std::string_view rest = in;
  auto read = range(rest, ordinal);
  if (!read) {
    if (const auto point = ordinal(rest)) {
      read = Specifier{.first = *point, .last = *point, .point = true};
    } else {
      read = range(rest, [&unit](std::string_view& end) { return named(end, unit); });
    }
  }
  if (!read || read->first < unit.min || read->last > unit.max || read->first > read->last) {
    return std::nullopt;
  }
  in = rest;
  return read;
}

// A `RootSpecifier`, its ordinals added to `out`: a specifier, with or without a step, or a name.
bool root_specifier(std::string_view& in, const Unit& unit, bool any, Ordinals& out) {
  if (const auto read = specifier(in, unit, any)) {
    std::uint64_t step = 1;
    std::uint32_t last = read->last;
    std::string_view rest = in;
    if (take(rest, "/")) {
      if (const auto given = ordinal(rest)) {
        if (*given == 0) {
          return false;
        }
        in = rest;
        step = *given;
        last = read->point ? unit.max : last;
      }
    }
    for (std::uint64_t value = read->first; value <= last; value += step) {
      out.insert(static_cast<std::uint32_t>(value));
    }
    return true;
  }
  const auto name = named(in, unit);
  if (name) {
    out.insert(*name);
  }
  return name.has_value();
}

std::optional<Ordinals> field(std::string_view& in, const Unit& unit, bool any = false) {
  Ordinals out;
  std::string_view rest = in;
  skip_space(rest);
  if (!root_specifier(rest, unit, any, out)) {
    return std::nullopt;
  }
  while (take(rest, ",")) {
    if (!root_specifier(rest, unit, any, out)) {
      return std::nullopt;
    }
  }
  skip_space(rest);
  in = rest;
  return out;
}

Ordinals all(const Unit& unit) {
  Ordinals out;
  for (std::uint32_t value = unit.min; value <= unit.max; ++value) {
    out.insert(value);
  }
  return out;
}

// The crate's `NextAfterQuery`: where the search begins in each unit, the first time it comes to
// it; from then on, and once a larger unit has moved on, at the unit's least ordinal.
class Query {
public:
  explicit Query(const core::tz::LocalTime& initial)
      : month_(initial.month), day_(initial.day), hour_(initial.hour), minute_(initial.minute),
        second_(initial.second) {}

  std::uint32_t month() { return bound(month_, kMonths); }
  std::uint32_t day_of_month() { return bound(day_, kDaysOfMonth); }
  std::uint32_t hour() { return bound(hour_, kHours); }
  std::uint32_t minute() { return bound(minute_, kMinutes); }
  std::uint32_t second() { return bound(second_, kSeconds); }

  void reset_month() {
    month_.reset();
    reset_day_of_month();
  }
  void reset_day_of_month() {
    day_.reset();
    reset_hour();
  }
  void reset_hour() {
    hour_.reset();
    reset_minute();
  }
  void reset_minute() {
    minute_.reset();
    second_.reset();
  }

private:
  static std::uint32_t bound(std::optional<std::uint32_t>& initial, const Unit& unit) {
    return std::exchange(initial, std::nullopt).value_or(unit.min);
  }

  std::optional<std::uint32_t> month_;
  std::optional<std::uint32_t> day_;
  std::optional<std::uint32_t> hour_;
  std::optional<std::uint32_t> minute_;
  std::optional<std::uint32_t> second_;
};

std::uint32_t days_in_month(std::uint32_t year, std::uint32_t month) {
  const std::chrono::year_month_day_last last{
      std::chrono::year{static_cast<int>(year)},
      std::chrono::month_day_last{std::chrono::month{month}}};
  return static_cast<unsigned>(last.day());
}

core::NaiveDate date_of(std::uint32_t year, std::uint32_t month, std::uint32_t day) {
  const auto date = core::NaiveDate::from_ymd_opt(static_cast<std::int32_t>(year), month, day);
  if (!date) {
    throw std::logic_error("a day of the calendar");
  }
  return *date;
}

// `number_from_sunday`: 1970-01-01, day 0, was a Thursday, and no year here is before it.
std::uint32_t day_of_week(core::NaiveDate date) {
  return (static_cast<std::uint32_t>(date.to_epoch_days() + 4) % 7) + 1;
}

} // namespace

std::expected<Schedule, std::string> Schedule::parse(std::string_view expression) {
  Schedule schedule;
  if (schedule.read_shorthand(expression) || schedule.read_longhand(expression)) {
    return schedule;
  }
  return std::unexpected("Invalid expression: Invalid cron expression.");
}

bool Schedule::read_shorthand(std::string_view in) {
  skip_space(in);
  seconds_ = {0};
  minutes_ = {0};
  hours_ = {0};
  days_of_month_ = all(kDaysOfMonth);
  months_ = all(kMonths);
  days_of_week_ = all(kDaysOfWeek);
  years_ = all(kYears);
  if (take(in, "@yearly")) {
    days_of_month_ = {1};
    months_ = {1};
  } else if (take(in, "@monthly")) {
    days_of_month_ = {1};
  } else if (take(in, "@weekly")) {
    days_of_week_ = {1};
  } else if (take(in, "@hourly")) {
    hours_ = all(kHours);
  } else if (!take(in, "@daily")) {
    return false;
  }
  skip_space(in);
  return in.empty();
}

bool Schedule::read_longhand(std::string_view in) {
  const auto read = [&in](Ordinals& to, const Unit& unit, bool any = false) {
    auto ordinals = field(in, unit, any);
    if (ordinals) {
      to = std::move(*ordinals);
    }
    return ordinals.has_value();
  };
  if (!read(seconds_, kSeconds) || !read(minutes_, kMinutes) || !read(hours_, kHours) ||
      !read(days_of_month_, kDaysOfMonth, true) || !read(months_, kMonths) ||
      !read(days_of_week_, kDaysOfWeek, true)) {
    return false;
  }
  if (in.empty()) {
    years_ = all(kYears);
    return true;
  }
  return read(years_, kYears) && in.empty();
}

std::optional<core::Timestamp> Schedule::next_after(const core::tz::Zone& zone,
                                                    core::Timestamp instant) const {
  const core::tz::LocalTime initial = zone.at(instant + core::Duration::seconds(1));
  // The ordinals from `from` on; when it is not itself one of them, the smaller units start afresh.
  const auto from = [](const Ordinals& ordinals, std::uint32_t from, auto start_afresh) {
    if (!ordinals.contains(from)) {
      start_afresh();
    }
    return std::ranges::subrange(ordinals.lower_bound(from), ordinals.end());
  };

  Query query(initial);
  const auto first_year = static_cast<std::uint32_t>(std::max(initial.year, 0));
  for (const std::uint32_t year :
       std::ranges::subrange(years_.lower_bound(first_year), years_.end())) {
    for (const std::uint32_t month : from(months_, query.month(), [&] { query.reset_month(); })) {
      const std::uint32_t last_day = days_in_month(year, month);
      std::uint32_t first_day = query.day_of_month();
      if (!days_of_month_.contains(first_day)) {
        query.reset_day_of_month();
      }
      // The day of `instant` may be past the end of the first month of a later year.
      first_day = std::min(first_day, last_day);
      for (const std::uint32_t day : std::ranges::subrange(days_of_month_.lower_bound(first_day),
                                                           days_of_month_.upper_bound(last_day))) {
        const core::NaiveDate date = date_of(year, month, day);
        if (days_of_week_.contains(day_of_week(date))) {
          for (const std::uint32_t hour : from(hours_, query.hour(), [&] { query.reset_hour(); })) {
            for (const std::uint32_t minute :
                 from(minutes_, query.minute(), [&] { query.reset_minute(); })) {
              for (const std::uint32_t second : from(seconds_, query.second(), [] {})) {
                const auto found = core::tz::local_to_utc(
                    zone, {.date = date, .hour = hour, .minute = minute, .second = second});
                if (const auto single = found.single()) {
                  return single;
                }
              }
              query.reset_minute();
            }
            query.reset_hour();
          }
        }
        query.reset_day_of_month();
      }
      query.reset_month();
    }
  }
  return std::nullopt;
}

} // namespace eros::server::cron
