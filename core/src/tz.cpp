// SPDX-License-Identifier: MIT
#include "eros/core/tz.hpp"

#include "time_internal.hpp"
#include "tz_internal.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

namespace eros::core::tz {

namespace {

// The rows of the table, as `tools/tz-golden/src/table.rs` describes them, built positionally.
struct Span {
  constexpr Span(std::int32_t offset, std::uint16_t abbreviation)
      : offset{offset}, abbreviation{abbreviation} {}

  std::int32_t offset;
  std::uint16_t abbreviation;
};

struct ZoneData {
  constexpr ZoneData(std::uint16_t first_span, std::uint32_t begin, std::uint32_t end)
      : first_span{first_span}, begin{begin}, end{end} {}

  std::uint16_t first_span;
  std::uint32_t begin;
  std::uint32_t end;
};

struct ZoneName {
  constexpr ZoneName(std::string_view name, std::uint16_t data) : name{name}, data{data} {}

  std::string_view name;
  std::uint16_t data;
};

#include "tz_table.inc"

constexpr std::int64_t kSecondsPerDay = 86'400;
// 1970-01-01 was a Thursday.
constexpr std::int64_t kEpochWeekday = 3;

std::span<const std::int64_t> transitions_of(const ZoneData& data) {
  return std::span{TRANSITION_AT}.subspan(data.begin, data.end - data.begin);
}

// How many of the zone's transitions are at or before `secs`.
std::size_t passed_at(const ZoneData& data, std::int64_t secs) {
  const std::span<const std::int64_t> at = transitions_of(data);
  return static_cast<std::size_t>(std::ranges::upper_bound(at, secs) - at.begin());
}

// The span in force once `passed` transitions are: that of the last of them, or the first.
const Span& span_after(const ZoneData& data, std::size_t passed) {
  return SPANS.at(passed == 0 ? data.first_span : TRANSITION_SPAN.at(data.begin + passed - 1));
}

const Span& span_at(std::size_t zone, std::int64_t secs) {
  const ZoneData& data = ZONE_DATA.at(ZONES.at(zone).data);
  return span_after(data, passed_at(data, secs));
}

// The index in `ZONES` of the zone named `name`.
std::optional<std::size_t> find(std::string_view name) {
  const auto* found = std::ranges::lower_bound(ZONES, name, {}, &ZoneName::name);
  if (found == ZONES.end() || found->name != name) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(found - ZONES.begin());
}

struct Local {
  std::int64_t days; // since 1970-01-01
  std::int64_t secs; // of the day
  const Span* span;
};

// chrono's `overflowing_naive_local`: the instant moved by its offset, which may leave chrono's
// date range by a day.
Local local(std::size_t zone, Timestamp instant) {
  const std::int64_t secs = instant.timestamp();
  const Span& span = span_at(zone, secs);
  const auto [days, secs_of_day] = floor_divmod(secs + span.offset, kSecondsPerDay);
  return {.days = days, .secs = secs_of_day, .span = &span};
}

} // namespace

std::expected<Zone, std::string> Zone::from_name(std::string_view name) {
  const auto index = find(name);
  if (!index) {
    return std::unexpected("failed to parse timezone");
  }
  return Zone{*index};
}

std::string_view Zone::name() const { return ZONES.at(index_).name; }

LocalTime Zone::at(Timestamp instant) const {
  const auto [days, secs, span] = local(index_, instant);
  const Civil date = civil_from_days(days);
  return {
      .year = static_cast<int>(date.year),
      .month = static_cast<int>(date.month),
      .day = static_cast<int>(date.day),
      .hour = static_cast<int>(secs / 3600),
      .minute = static_cast<int>((secs / 60) % 60),
      .second = static_cast<int>(secs % 60),
      .weekday = static_cast<int>(floor_divmod(days + kEpochWeekday, 7).remainder),
      .offset_seconds = span->offset,
      .abbreviation = std::string{ABBREVIATIONS.at(span->abbreviation)},
  };
}

NaiveDate Zone::local_date(Timestamp instant) const {
  const std::int64_t days = local(index_, instant).days;
  // Within a day of chrono's range, so within `int32`.
  const auto date = NaiveDate::from_epoch_days(static_cast<std::int32_t>(days));
  if (!date) {
    throw std::logic_error("Local time out of range for `NaiveDateTime`");
  }
  return *date;
}

LocalResult local_to_utc(const Zone& zone, const LocalDateTime& local) {
  const ZoneData& data = ZONE_DATA.at(ZONES.at(zone.index_).data);
  // The local time read as if it were UTC. No offset is as long as a day, so the instant lies in a
  // span in force within a day of it.
  const std::int64_t secs = (local.date.to_epoch_days() * kSecondsPerDay) +
                            (std::int64_t{local.hour} * 3600) + (std::int64_t{local.minute} * 60) +
                            local.second;
  LocalResult out;
  const std::size_t last = passed_at(data, secs + kSecondsPerDay);
  for (std::size_t passed = passed_at(data, secs - kSecondsPerDay); passed <= last; ++passed) {
    const std::int64_t utc = secs - span_after(data, passed).offset;
    if (passed_at(data, utc) == passed) {
      out.latest = Timestamp::from_timestamp(utc);
      out.earliest = out.earliest ? out.earliest : out.latest;
    }
  }
  return out;
}

std::size_t zone_count() { return ZONES.size(); }

std::span<const std::int64_t> transitions(std::string_view name) {
  const auto index = find(name);
  if (!index) {
    return {};
  }
  return transitions_of(ZONE_DATA.at(ZONES.at(*index).data));
}

} // namespace eros::core::tz
