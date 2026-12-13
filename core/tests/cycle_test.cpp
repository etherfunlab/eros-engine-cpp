// SPDX-License-Identifier: MIT
#include "eros/core/cycle.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/time.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

using namespace eros::core;

namespace {

// `Option::unwrap`.
template <class T> T unwrap(const std::optional<T>& value) {
  if (!value) {
    throw std::logic_error("called `Option::unwrap()` on a `None` value");
  }
  return *value;
}

Timestamp t(std::uint32_t m, std::uint32_t d, std::uint32_t h) {
  return unwrap(Timestamp::with_ymd_and_hms(2026, m, d, h, 0, 0));
}

Timestamp at(std::string_view text) { return unwrap(parse_rfc3339(text)); }

PastEvent period(Timestamp a, Timestamp b) {
  return PastEvent{.kind = EventKind::Period, .started_at = a, .ends_at = b};
}

PastEvent scare(Timestamp a, Timestamp b) {
  return PastEvent{.kind = EventKind::PeriodScare, .started_at = a, .ends_at = b};
}

// The anchor row starts 2026-01-01T08:00Z and lasts three days, so `due(1)` is
// 2026-01-29T08:00Z and `due(2)` 2026-02-26T08:00Z.
CycleRows rows(std::optional<PastEvent> scare) {
  return CycleRows{.period = period(t(1, 1, 8), t(1, 4, 8)), .scare = scare};
}

} // namespace

TEST_CASE("cycle::period_days_by_health") {
  REQUIRE(period_days(Health::Strong) == 1);
  REQUIRE(period_days(Health::Normal) == 3);
  REQUIRE(period_days(Health::Weak) == 5);
}

TEST_CASE("cycle::no_anchor_no_cycle") {
  const CycleRows only_scare{.period = std::nullopt, .scare = scare(t(1, 27, 10), t(1, 31, 8))};
  REQUIRE(state(only_scare, Health::Normal, t(1, 28, 0)) == std::nullopt);
  REQUIRE(next_period_start(only_scare, t(1, 28, 0)) == std::nullopt);
  REQUIRE(latest_period(only_scare, Health::Normal, t(1, 28, 0)) == std::nullopt);
}

TEST_CASE("cycle::the_anchor_row_keeps_its_own_span") {
  // An old seven-day row, read as `strong`: still the row's span.
  const CycleRows long_row{.period = period(t(1, 1, 8), t(1, 8, 8)), .scare = std::nullopt};
  REQUIRE(state(long_row, Health::Strong, t(1, 5, 0)) == period(t(1, 1, 8), t(1, 8, 8)));
}

TEST_CASE("cycle::a_period_comes_on_every_due_moment") {
  const CycleRows r = rows(std::nullopt);
  const auto us = Duration::microseconds(1);
  REQUIRE(state(r, Health::Normal, t(1, 10, 0)) == std::nullopt);
  REQUIRE(state(r, Health::Normal, t(1, 29, 8) - us) == std::nullopt);
  REQUIRE(state(r, Health::Normal, t(1, 29, 8)) == period(t(1, 29, 8), t(2, 1, 8)));
  REQUIRE(state(r, Health::Normal, t(2, 1, 8) - us) == period(t(1, 29, 8), t(2, 1, 8)));
  REQUIRE(state(r, Health::Normal, t(2, 1, 8)) == std::nullopt);
  REQUIRE(state(r, Health::Normal, t(2, 26, 8)) == period(t(2, 26, 8), t(3, 1, 8)));
}

TEST_CASE("cycle::health_is_read_when_derived") {
  const CycleRows r = rows(std::nullopt);
  REQUIRE(unwrap(state(r, Health::Strong, t(1, 29, 8))).ends_at == t(1, 30, 8));
  REQUIRE(unwrap(state(r, Health::Weak, t(1, 29, 8))).ends_at == t(2, 3, 8));
}

TEST_CASE("cycle::a_scare_in_the_window_delays_that_period_only") {
  const PastEvent s = scare(t(1, 27, 10), t(1, 31, 8)); // ends due + 2 days
  const CycleRows r = rows(s);
  REQUIRE(state(r, Health::Normal, t(1, 28, 0)) == s);
  REQUIRE(state(r, Health::Normal, t(1, 30, 0)) == s);
  REQUIRE(state(r, Health::Normal, t(1, 31, 8)) == period(t(1, 31, 8), t(2, 3, 8)));
  REQUIRE(state(r, Health::Normal, t(2, 3, 8)) == std::nullopt);
  // The grid did not move.
  REQUIRE(state(r, Health::Normal, t(2, 26, 8)) == period(t(2, 26, 8), t(3, 1, 8)));
}

// The window is `[due - 3 days, due)` (spec §5): a scare that starts on
// its first instant delays that period; one that starts on the due
// moment belongs to no cycle. Under way, either row reads as late, so
// the second is read once it has ended.
TEST_CASE("cycle::the_scare_window_holds_its_start_and_not_the_due_moment") {
  const PastEvent first = scare(t(1, 26, 8), t(1, 30, 8));
  const CycleRows r = rows(first);
  REQUIRE(state(r, Health::Normal, t(1, 29, 8)) == first);
  REQUIRE(state(r, Health::Normal, t(1, 30, 8)) == period(t(1, 30, 8), t(2, 2, 8)));
  REQUIRE(next_period_start(r, t(1, 27, 0)) == t(1, 30, 8));

  const PastEvent on_due = scare(t(1, 29, 8), t(1, 30, 8));
  const CycleRows r_on_due = rows(on_due);
  REQUIRE(state(r_on_due, Health::Normal, t(1, 29, 12)) == on_due);
  REQUIRE(state(r_on_due, Health::Normal, t(1, 30, 12)) == period(t(1, 29, 8), t(2, 1, 8)));
}

TEST_CASE("cycle::a_scare_that_ends_before_the_due_moment_delays_nothing") {
  // Old one-hour rows.
  const std::array<PastEvent, 2> old_rows{
      scare(t(1, 20, 10), t(1, 20, 11)),
      scare(t(1, 28, 10), t(1, 28, 11)),
  };
  for (const PastEvent& s : old_rows) {
    REQUIRE(state(rows(s), Health::Normal, t(1, 29, 8)) == period(t(1, 29, 8), t(2, 1, 8)));
  }
}

TEST_CASE("cycle::next_due_is_strictly_after") {
  REQUIRE(next_due(t(1, 1, 8), t(1, 1, 8)) == t(1, 29, 8));
  REQUIRE(next_due(t(1, 1, 8), t(1, 29, 8)) == t(2, 26, 8));
}

TEST_CASE("cycle::the_next_period_start") {
  REQUIRE(next_period_start(rows(std::nullopt), t(1, 10, 0)) == t(1, 29, 8));
  const CycleRows late = rows(scare(t(1, 27, 10), t(1, 31, 8)));
  REQUIRE(next_period_start(late, t(1, 28, 0)) == t(1, 31, 8));
  REQUIRE(next_period_start(rows(std::nullopt), t(1, 30, 0)) == t(2, 26, 8));
  // A scare under way in the next cycle's window.
  const CycleRows next = rows(scare(t(2, 24, 8), t(2, 28, 8)));
  REQUIRE(next_period_start(next, t(2, 24, 12)) == t(2, 28, 8));
}

TEST_CASE("cycle::the_latest_period") {
  const CycleRows r = rows(std::nullopt);
  // The anchor row.
  REQUIRE(latest_period(r, Health::Normal, t(1, 20, 0)) == period(t(1, 1, 8), t(1, 4, 8)));
  // Ended a day ago.
  REQUIRE(latest_period(r, Health::Normal, t(2, 2, 8)) == period(t(1, 29, 8), t(2, 1, 8)));
  // Due has passed, the period has not started.
  const CycleRows late = rows(scare(t(1, 27, 10), t(1, 31, 8)));
  REQUIRE(latest_period(late, Health::Normal, t(1, 30, 0)) == std::nullopt);
  // The delayed period, from its first instant.
  REQUIRE(latest_period(late, Health::Normal, t(1, 31, 8)) == period(t(1, 31, 8), t(2, 3, 8)));
}

TEST_CASE("cycle::a_scare_ends_one_to_three_days_late") {
  // Thirds of the roll: 1/3 and 2/3 open the second and third.
  const auto cases = std::to_array<std::pair<double, int>>({
      {0.0, 1},
      {1.0 / 3.0, 2},
      {0.5, 2},
      {2.0 / 3.0, 3},
      {0.99, 3},
      {1.0, 3},
  });
  for (const auto& [roll, days] : cases) {
    REQUIRE(scare_ends(t(1, 29, 8), roll) == t(1, 29, 8) + Duration::days(days));
  }
}

TEST_CASE("cycle::scare_ends reads a roll beyond the range as Rust's release build does") {
  // `(roll * 3.0) as i64` saturates to `i64::MAX`; `+ 1` wraps to `i64::MIN`, which clamps to 1.
  const Timestamp due = t(1, 29, 8);
  constexpr double kInf = std::numeric_limits<double>::infinity();
  for (const double roll : {1e20, kInf, std::numeric_limits<double>::max()}) {
    REQUIRE(scare_ends(due, roll) == due + Duration::days(1));
  }
  // The other end and NaN saturate to `i64::MIN` and 0, and come out at one day without a wrap.
  for (const double roll : {-1e20, -kInf, std::numeric_limits<double>::quiet_NaN()}) {
    REQUIRE(scare_ends(due, roll) == due + Duration::days(1));
  }
  // The largest roll whose product still fits `i64` keeps the clamp at three days.
  REQUIRE(scare_ends(due, 3.0e18) == due + Duration::days(3));
}

TEST_CASE(
    "cycle::cycles are counted in whole microseconds, rounded toward the past, before 1970 too") {
  // A negative epoch time whose microsecond count is not exact.
  const Timestamp anchor = at("1969-12-01T00:00:00.0000005Z");
  const auto days = [](std::int64_t n) { return Duration::days(n); };
  const CycleRows r{.period = period(anchor, anchor + days(3)), .scare = std::nullopt};
  const Timestamp due1 = anchor + days(28);
  REQUIRE(due1 == at("1969-12-29T00:00:00.0000005Z"));
  // 501 ns before the first due moment the whole microseconds still read as cycle 0; 500 ns
  // before it they read as cycle 1.
  const Timestamp due1_less_501ns = at("1969-12-28T23:59:59.999999999Z");
  const Timestamp due1_less_500ns = at("1969-12-29T00:00:00Z");
  const Timestamp due1_less_1ns = at("1969-12-29T00:00:00.000000499Z");
  const Timestamp anchor_less_1ns = at("1969-12-01T00:00:00.000000499Z");
  REQUIRE(next_due(anchor, due1_less_501ns) == due1);
  REQUIRE(next_due(anchor, due1_less_500ns) == anchor + days(56));
  REQUIRE(next_due(anchor, due1_less_1ns) == anchor + days(56));
  REQUIRE(next_due(anchor, anchor_less_1ns) == due1);
  REQUIRE(latest_period(r, Health::Normal, due1_less_501ns) == period(anchor, anchor + days(3)));
  REQUIRE(latest_period(r, Health::Normal, due1_less_500ns) == std::nullopt);
  REQUIRE(latest_period(r, Health::Normal, anchor_less_1ns) == period(anchor, anchor + days(3)));
  REQUIRE(latest_period(r, Health::Normal, anchor - days(1)) == std::nullopt);
  REQUIRE(state(r, Health::Normal, due1_less_1ns) == std::nullopt);
  REQUIRE(state(r, Health::Normal, due1) == period(due1, due1 + days(3)));
}

TEST_CASE("cycle::cycles across chrono's whole range wrap as upstream's release build does") {
  const Timestamp min = at("-262143-01-01T00:00:00Z");
  const Timestamp max = at("+262142-12-31T23:59:59.999999999Z");
  // The microsecond difference leaves int64 and wraps, as Rust's release profile does.
  REQUIRE(next_due(min, max) == at("-262143-01-29T00:00:00Z"));
  REQUIRE_THROWS_WITH(next_due(max, min), "`DateTime + TimeDelta` overflowed");
}
