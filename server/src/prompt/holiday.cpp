// SPDX-License-Identifier: MIT
#include "prompt/holiday.hpp"

#include "eros/core/debug_str.hpp"
#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "log.hpp"
#include "prompt/holiday_internal.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::holiday {

namespace {

// The rows of the table, as `tools/holiday-golden/src/table.rs` describes them, built positionally.
struct Festival {
  constexpr Festival(std::uint16_t day, std::uint8_t name) : day{day}, name{name} {}

  std::uint16_t day;
  std::uint8_t name;
};

struct Item {
  constexpr Item(std::uint16_t label, std::uint16_t series) : label{label}, series{series} {}

  std::uint16_t label;
  std::uint16_t series;
};

struct RegionCalendar {
  constexpr RegionCalendar(std::uint8_t country, std::uint16_t region, std::uint16_t calendar)
      : country{country}, region{region}, calendar{calendar} {}

  std::uint8_t country;
  std::uint16_t region;
  std::uint16_t calendar;
};

struct ZoneCountry {
  constexpr ZoneCountry(std::string_view zone, std::uint8_t country)
      : zone{zone}, country{country} {}

  std::string_view zone;
  std::uint8_t country;
};

#include "prompt/holiday_table.inc"

// The region whose calendar is the whole country's.
constexpr auto NATIONAL = static_cast<std::uint16_t>(
    std::ranges::lower_bound(REGIONS, std::string_view{"National"}) - REGIONS.begin());

constexpr std::string_view kTarget = "eros_engine_cpp::holiday";

// The longest raw locale value kept, in bytes, and the most characters of a time zone the WARN
// shows.
constexpr std::size_t MAX_RAW_LEN = 64;

// A day neither the festivals nor a country's calendar have.
struct FixedDay {
  std::uint32_t month;
  std::uint32_t day;
  std::string_view name;
  // Left out where a name the day already has contains this; empty for a day never left out.
  std::string_view unless;
};

constexpr std::array FIXED = {
    FixedDay{.month = 1, .day = 1, .name = "新年快乐", .unless = "New Year"},
    FixedDay{.month = 2, .day = 14, .name = "情人节", .unless = ""},
    FixedDay{.month = 12, .day = 24, .name = "平安夜", .unless = ""},
    FixedDay{.month = 12, .day = 25, .name = "Season's Greetings", .unless = "Christmas"},
};

// The index of `name` in `names`, which is in byte order.
template <class Index>
std::optional<Index> index_of(std::span<const std::string_view> names, std::string_view name) {
  const auto found = std::ranges::lower_bound(names, name);
  if (found == names.end() || *found != name) {
    return std::nullopt;
  }
  return static_cast<Index>(found - names.begin());
}

// The day as the table counts it; nullopt for one it cannot hold.
std::optional<std::uint16_t> table_day(core::NaiveDate date) {
  const std::int32_t days = date.to_epoch_days();
  if (!std::in_range<std::uint16_t>(days)) {
    return std::nullopt;
  }
  return static_cast<std::uint16_t>(days);
}

// Run `index` of `values`, laid out one after another with the runs' bounds in `bounds`.
template <class T>
std::span<const T> run_of(std::span<const T> values, std::span<const std::uint16_t> bounds,
                          std::size_t index) {
  const std::span<const std::uint16_t> ends = bounds.subspan(index, 2);
  return values.subspan(ends.front(), static_cast<std::size_t>(ends.back() - ends.front()));
}

std::span<const std::uint16_t> days_of(const Item& item) {
  return run_of<std::uint16_t>(SERIES_DAYS, SERIES, item.series);
}

// The calendar of the region where the country has one for it, else the whole country's.
std::span<const Item> calendar_of(CountryCode country, std::optional<SubDivision> region) {
  for (const std::uint16_t wanted : {region ? region->index() : NATIONAL, NATIONAL}) {
    const std::pair key{country.index(), wanted};
    const auto* const found =
        std::ranges::lower_bound(REGION_CALENDARS, key, {}, [](const RegionCalendar& row) {
          return std::pair{row.country, row.region};
        });
    if (found != REGION_CALENDARS.end() && std::pair{found->country, found->region} == key) {
      return run_of<Item>(ITEMS, CALENDARS, found->calendar);
    }
  }
  // Not reached: the generator checks that every country has a national calendar.
  return {};
}

// `trim`, a blank value being absent.
std::optional<std::string_view> given(std::optional<std::string_view> value) {
  if (!value) {
    return std::nullopt;
  }
  const std::string_view trimmed = core::trim(*value);
  return trimmed.empty() ? std::nullopt : std::optional{trimmed};
}

// The first `MAX_RAW_LEN` characters of `text`.
std::string_view shown(std::string_view text) {
  std::size_t end = 0;
  for (std::size_t count = 0; count < MAX_RAW_LEN && end < text.size(); ++count) {
    core::next_char(text, end);
  }
  return text.substr(0, end);
}

} // namespace

std::optional<CountryCode> CountryCode::parse(std::string_view code) {
  const auto index = index_of<std::uint8_t>(COUNTRIES, code);
  return index ? std::optional{CountryCode{*index}} : std::nullopt;
}

std::optional<CountryCode> CountryCode::of_zone(const core::tz::Zone& zone) {
  const auto* const found =
      std::ranges::lower_bound(ZONE_COUNTRIES, zone.name(), {}, &ZoneCountry::zone);
  if (found == ZONE_COUNTRIES.end() || found->zone != zone.name()) {
    return std::nullopt;
  }
  return CountryCode{found->country};
}

std::string_view CountryCode::name() const { return COUNTRIES.at(index_); }

std::optional<SubDivision> SubDivision::parse(std::string_view code) {
  const std::string_view trimmed = core::trim(code);
  std::string name{trimmed};
  if (!trimmed.empty() && trimmed.front() >= '0' && trimmed.front() <= '9') {
    name.insert(0, "_");
  }
  const auto index = index_of<std::uint16_t>(REGIONS, name);
  return index ? std::optional{SubDivision{*index}} : std::nullopt;
}

std::string_view SubDivision::name() const { return REGIONS.at(index_); }

UserLocale UserLocale::resolve(std::optional<std::string_view> timezone,
                               std::optional<std::string_view> country,
                               std::optional<std::string_view> region) {
  UserLocale out;
  if (const auto name = given(timezone)) {
    if (const auto zone = core::tz::Zone::from_name(*name)) {
      out.timezone = *zone;
    } else {
      log::warn(kTarget,
                std::format("unparseable user_timezone; treated as absent user_timezone={}",
                            core::json::debug_str(shown(*name))));
    }
  }
  if (const auto code = given(country)) {
    out.country = CountryCode::parse(*code);
    if (out.country && region) {
      out.region = SubDivision::parse(*region);
    }
  } else if (out.timezone) {
    out.country = CountryCode::of_zone(*out.timezone);
  }
  return out;
}

std::optional<core::NaiveDate> UserLocale::local_date(core::Timestamp now) const {
  return timezone ? std::optional{timezone->local_date(now)} : std::nullopt;
}

std::vector<std::string> holidays_on(core::NaiveDate date, std::optional<CountryCode> country,
                                     std::optional<SubDivision> region) {
  std::vector<std::string> names;
  const auto push = [&names](std::string_view name) {
    if (!std::ranges::contains(names, name)) {
      names.emplace_back(name);
    }
  };
  if (const auto day = table_day(date)) {
    const auto* const festival = std::ranges::lower_bound(FESTIVALS, *day, {}, &Festival::day);
    if (festival != FESTIVALS.end() && festival->day == *day) {
      push(FESTIVAL_NAMES.at(festival->name));
    }
    if (country) {
      for (const Item& item : calendar_of(*country, region)) {
        if (std::ranges::binary_search(days_of(item), *day)) {
          push(LABELS.at(item.label));
        }
      }
    }
  }
  for (const FixedDay& fixed : FIXED) {
    const auto covers = [&fixed](const std::string& name) { return name.contains(fixed.unless); };
    if (date.month() == fixed.month && date.day() == fixed.day &&
        (fixed.unless.empty() || !std::ranges::any_of(names, covers))) {
      push(fixed.name);
    }
  }
  return names;
}

Holidays upcoming(const UserLocale& locale, core::Timestamp now) {
  Holidays out;
  const auto today = locale.local_date(now);
  if (!today) {
    return out;
  }
  for (std::uint8_t ahead = 0; ahead <= LOOKAHEAD_DAYS; ++ahead) {
    const auto date = today->checked_add_days(ahead);
    if (!date) {
      continue;
    }
    auto names = holidays_on(*date, locale.country, locale.region);
    if (!names.empty()) {
      out.emplace_back(ahead, std::move(names));
    }
  }
  return out;
}

std::optional<std::string> bounded_raw(const std::optional<std::string>& value) {
  if (!value) {
    return std::nullopt;
  }
  const std::string_view trimmed = core::trim(*value);
  if (trimmed.empty() || trimmed.size() > MAX_RAW_LEN) {
    return std::nullopt;
  }
  return std::string{trimmed};
}

void record_raw(core::Value& metadata, const std::optional<std::string>& timezone,
                const std::optional<std::string>& country,
                const std::optional<std::string>& region) {
  const auto record = [&metadata](const char* key, const std::optional<std::string>& value) {
    if (auto kept = bounded_raw(value)) {
      metadata[key] = std::move(*kept);
    }
  };
  record("user_timezone", timezone);
  record("user_country", country);
  record("user_region", region);
}

std::span<const std::string_view> country_names() { return COUNTRIES; }
std::span<const std::string_view> region_names() { return REGIONS; }

std::vector<core::NaiveDate> public_days(CountryCode country, std::optional<SubDivision> region) {
  std::set<std::uint16_t> days;
  for (const Item& item : calendar_of(country, region)) {
    const auto of_item = days_of(item);
    days.insert(of_item.begin(), of_item.end());
  }
  std::vector<core::NaiveDate> out;
  out.reserve(days.size());
  for (const std::uint16_t day : days) {
    if (const auto date = core::NaiveDate::from_epoch_days(day)) {
      out.push_back(*date);
    }
  }
  return out;
}

} // namespace eros::server::holiday
