// SPDX-License-Identifier: MIT
#include "prompt/anniversary.hpp"

#include "prompt/holiday.hpp"

#include "eros/core/text.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <string_view>
#include <tuple>
#include <utility>

namespace eros::server::anniversary {

namespace {

using store::repo::journal::JournalRow;

bool is_leap(std::int64_t year) { return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0; }

std::uint32_t days_in_month(std::int64_t year, std::uint32_t month) {
  constexpr std::array<std::uint32_t, 12> DAYS = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  return month == 2 && is_leap(year) ? 29 : DAYS.at(month - 1);
}

// chrono's `NaiveDate::checked_add_months`: the same day `months` later, clamped to the last day
// of a shorter month; nullopt outside chrono's range.
std::optional<core::NaiveDate> checked_add_months(core::NaiveDate date, std::uint32_t months) {
  const std::int64_t total = (std::int64_t{date.year()} * 12) + (date.month() - 1) + months;
  const std::int64_t year = total >= 0 ? total / 12 : ((total + 1) / 12) - 1;
  const auto month = static_cast<std::uint32_t>(total - (year * 12) + 1);
  if (year < INT32_MIN || year > INT32_MAX) {
    return std::nullopt;
  }
  const std::uint32_t day = std::min(date.day(), days_in_month(year, month));
  return core::NaiveDate::from_ymd_opt(static_cast<std::int32_t>(year), month, day);
}

std::string when_text(std::uint64_t ahead) {
  switch (ahead) {
  case 0:
    return "今天";
  case 1:
    return "明天";
  default:
    return std::format("{} 天后", ahead);
  }
}

// The first meeting's line for `today`, with the date it falls on. Months 1..=11 render on the day
// only; from 12 months on the yearly date renders from `LOOKAHEAD_DAYS` ahead. A day past a month's
// end clamps to its last day (`01-31` + 1 month is `02-28`, `02-29` + 1 year is `02-28`).
std::optional<std::pair<core::NaiveDate, std::string>> first_meet_line(core::NaiveDate met_on,
                                                                       core::NaiveDate today) {
  const auto after = [met_on](std::uint32_t months) { return checked_add_months(met_on, months); };
  for (std::uint32_t n = 1; n <= 11; ++n) {
    if (after(n) == today) {
      return std::pair{today, std::format("今天是你们认识满 {} 个月的日子。", n)};
    }
  }
  for (std::uint64_t ahead = 0; ahead <= holiday::LOOKAHEAD_DAYS; ++ahead) {
    const auto date = today.checked_add_days(ahead);
    if (!date) {
      continue;
    }
    const std::int64_t diff = std::int64_t{date->year()} - met_on.year();
    if (diff < 1 || !std::in_range<std::uint32_t>(diff)) {
      continue;
    }
    const auto years = static_cast<std::uint32_t>(diff);
    if (after(12 * years) != *date) {
      continue;
    }
    return std::pair{*date, std::format("{}是你们认识满 {} 年的日子。", when_text(ahead), years)};
  }
  return std::nullopt;
}

} // namespace

std::vector<std::string> anniversary_lines(std::span<const JournalRow> rows,
                                           std::optional<core::NaiveDate> today) {
  if (!today) {
    return {};
  }
  // `(not the first meeting, date, line)`; the sort is stable.
  std::vector<std::tuple<bool, core::NaiveDate, std::string>> hits;
  for (const JournalRow& r : rows) {
    if (r.realm != "real") {
      continue;
    }
    if (r.kind == "first_meet") {
      if (auto hit = first_meet_line(r.occurred_on, *today)) {
        hits.emplace_back(false, hit->first, std::move(hit->second));
      }
    } else if (r.recurrence == "on_due" && r.due_on == today) {
      const std::string_view summary =
          core::trim_end_matches(core::trim(r.summary), [](char32_t c) { return c == U'。'; });
      hits.emplace_back(true, *today, std::format("今天是你们约好的日子：{}。", summary));
    }
  }
  std::ranges::stable_sort(
      hits, {}, [](const auto& hit) { return std::pair{std::get<0>(hit), std::get<1>(hit)}; });
  std::vector<std::string> lines;
  for (auto& hit : hits) {
    if (lines.size() == ANNIVERSARY_MAX_LINES) {
      break;
    }
    lines.push_back(std::move(std::get<2>(hit)));
  }
  return lines;
}

} // namespace eros::server::anniversary
