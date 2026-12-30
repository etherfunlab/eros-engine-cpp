// SPDX-License-Identifier: MIT
#include "cron.hpp"

#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"

#include <catch2/catch_test_macros.hpp>

#include <stdexcept>
#include <string>
#include <string_view>

namespace {

using eros::core::format_rfc3339;
using eros::core::parse_rfc3339;
using eros::core::tz::Zone;
using eros::server::cron::Schedule;

// The instant `expression` names next after `instant` in `zone`, as RFC 3339; `none`, or the
// error.
std::string next(std::string_view expression, std::string_view instant,
                 std::string_view zone = "UTC") {
  const auto schedule = Schedule::parse(expression);
  if (!schedule) {
    return schedule.error();
  }
  const auto after = parse_rfc3339(instant);
  if (!after) {
    throw std::logic_error("invalid test instant");
  }
  const auto found = schedule->next_after(Zone::from_name(zone).value(), *after);
  return found ? format_rfc3339(*found) : "none";
}

// A Friday.
constexpr std::string_view kNow = "2026-12-25T10:20:30Z";
constexpr std::string_view kInvalid = "Invalid expression: Invalid cron expression.";

} // namespace

TEST_CASE("cron::the default snapshot schedule") {
  // 23:00 in Singapore is 15:00Z.
  CHECK(next("0 0 23 * * *", kNow, "Asia/Singapore") == "2026-12-25T15:00:00Z");
  // The search starts a second on, so a schedule does not name the instant it is asked at.
  CHECK(next("0 0 23 * * *", "2026-12-25T14:59:59Z", "Asia/Singapore") == "2026-12-25T15:00:00Z");
  CHECK(next("0 0 23 * * *", "2026-12-25T15:00:00Z", "Asia/Singapore") == "2026-12-26T15:00:00Z");
  CHECK(next("0 0 23 * * *", "2026-12-25T14:59:59.5Z", "Asia/Singapore") == "2026-12-25T15:00:00Z");
}

TEST_CASE("cron::fields, lists, ranges, steps and names") {
  CHECK(next("* * * * * *", kNow) == "2026-12-25T10:20:31Z");
  CHECK(next("5,10 * * * * *", kNow) == "2026-12-25T10:21:05Z");
  CHECK(next("0 15-18 * * * *", kNow) == "2026-12-25T11:15:00Z");
  CHECK(next("0 */7 * * * *", kNow) == "2026-12-25T10:21:00Z");
  CHECK(next("0 0 1-9/4 * * *", kNow) == "2026-12-26T01:00:00Z");
  // A number with a step counts from there to the field's end.
  CHECK(next("0 25/30 * * * *", kNow) == "2026-12-25T10:25:00Z");
  CHECK(next("0 25/30 * * * *", "2026-12-25T10:25:00Z") == "2026-12-25T10:55:00Z");
  // Day 1 of the week is Sunday; names come short or long, in any case.
  CHECK(next("0 0 0 * * 1", kNow) == "2026-12-27T00:00:00Z");
  CHECK(next("0 0 0 * * SUN", kNow) == "2026-12-27T00:00:00Z");
  CHECK(next("0 0 0 * * Mon-thurs/2", kNow) == "2026-12-28T00:00:00Z");
  CHECK(next("0 0 0 1 March,oct *", kNow) == "2027-03-01T00:00:00Z");
  // Both day fields must match; `?` stands for `*` in them.
  CHECK(next("0 0 0 13 * Fri", kNow) == "2027-08-13T00:00:00Z");
  CHECK(next("0 0 0 ? * 2", kNow) == "2026-12-28T00:00:00Z");
  CHECK(next("0 0 0 1 * ?", kNow) == "2027-01-01T00:00:00Z");
  CHECK(next("0 0 0 29 2 *", kNow) == "2028-02-29T00:00:00Z");
  CHECK(next("0 0 0 30 2 *", kNow) == "none");
  // White space may stand around numbers and names, and need not part the fields otherwise.
  CHECK(next(" 0\t0  12 - 13 *\n* * ", kNow) == "2026-12-25T12:00:00Z");
  CHECK(next("0 0 0***", kNow) == "2026-12-26T00:00:00Z");
}

TEST_CASE("cron::years") {
  CHECK(next("0 0 0 31 12 * 2026-2027", "2026-12-31T00:00:00Z") == "2027-12-31T00:00:00Z");
  CHECK(next("0 0 0 1 1 * 2026", kNow) == "none");
  // The crate begins a later year at the instant's own month and day, so it misses this one.
  CHECK(next("0 0 0 1 1 * 2030", kNow) == "none");
  CHECK(next("0 0 0 * * * 2030", kNow) == "2030-12-26T00:00:00Z");
  CHECK(next("0 0 0 * * * 2100", "2024-02-29T02:00:00Z") == "2100-03-01T00:00:00Z");
}

TEST_CASE("cron::shorthands") {
  CHECK(next("@yearly", kNow) == "2027-01-01T00:00:00Z");
  CHECK(next("@monthly", kNow) == "2027-01-01T00:00:00Z");
  CHECK(next("@weekly", kNow) == "2026-12-27T00:00:00Z");
  CHECK(next(" @daily ", kNow) == "2026-12-26T00:00:00Z");
  CHECK(next("@hourly", kNow) == "2026-12-25T11:00:00Z");
}

TEST_CASE("cron::one error for every mistake") {
  for (const std::string_view expression : {
           "",
           "not a cron",
           "* * * *",
           "* * * * *",
           "@dailyBla",
           "@Daily",
           "@annually",
           "60 * * * * *",
           "* * 24 * * *",
           "* * * 0 * *",
           "* * * * 13 *",
           "* * * * * 8",
           "* * * * * 0",
           "* * * * * * 1969",
           "* * * * * * 2101",
           "? * * * * *",
           "* * * * ? *",
           "5-3 * * * * *",
           "*/0 * * * * *",
           "Mon/2 * * * * *",
           "* * * * * Mon/2",
           "* * * * * Fri-Mon",
           "* * * * * 2-FRI",
           "* * * * * MON,TURTLE",
           "* * Jan * * *",
           "1, * * * * *",
           ",1 * * * * *",
           "1/ * * * * *",
           "10-12/* * * * * *",
           "99999999999 * * * * *",
           "*/99999999999 * * * * *",
           "* * * * * * * foo",
           "* * * * * *foo *",
           "-1 * * * * *",
       }) {
    INFO(expression);
    CHECK(next(expression, kNow) == kInvalid);
  }
}

TEST_CASE("cron::a local time skipped or repeated does not fire") {
  constexpr std::string_view kChicago = "America/Chicago";
  // 02:30 on 8 March 2026 does not come.
  CHECK(next("0 30 2 * * *", "2026-03-07T12:00:00Z", kChicago) == "2026-03-09T07:30:00Z");
  CHECK(next("0 0/30 * * * *", "2026-03-08T07:30:00Z", kChicago) == "2026-03-08T08:00:00Z");
  // 01:30 on 1 November 2026 comes twice, at 06:30Z and 07:30Z.
  CHECK(next("0 30 1 * * *", "2026-10-31T12:00:00Z", kChicago) == "2026-11-02T07:30:00Z");
  CHECK(next("0 0/30 * * * *", "2026-11-01T05:30:00Z", kChicago) == "2026-11-01T08:00:00Z");
}
