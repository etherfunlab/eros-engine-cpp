// SPDX-License-Identifier: MIT
#include "eros/core/json.hpp"
#include "eros/core/numeric.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "support/sorted_dump.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using eros::core::Duration;
using eros::core::Json;
using eros::core::Timestamp;
using eros::core::Uuid;

enum class Letter : std::uint8_t { A, B };

using LetterWire = std::pair<Letter, std::string_view>;
constexpr std::array<LetterWire, 2> kLetters{{{Letter::A, "alpha"}, {Letter::B, "beta"}}};

constexpr double kNan = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

Uuid uuid(std::string_view text) {
  const auto parsed = Uuid::parse(text);
  if (!parsed) {
    throw std::logic_error("test UUID does not parse");
  }
  return *parsed;
}

// `text` as chrono reads it; the test fails when chrono would reject it.
Timestamp at(std::string_view text) {
  const auto parsed = eros::core::parse_rfc3339(text);
  if (!parsed) {
    throw std::logic_error("test timestamp does not parse");
  }
  return *parsed;
}

// `Utc.with_ymd_and_hms(...).unwrap()`.
Timestamp ymd_hms(std::int32_t year, std::uint32_t month, std::uint32_t day, std::uint32_t hour,
                  std::uint32_t min, std::uint32_t sec) {
  const auto value = Timestamp::with_ymd_and_hms(year, month, day, hour, min, sec);
  if (!value) {
    throw std::logic_error("No such local time");
  }
  return *value;
}

Timestamp base_time() { return ymd_hms(2026, 12, 13, 6, 35, 31); }

// `DateTime::from_timestamp(secs, 0).unwrap()`.
Timestamp from_secs(std::int64_t secs) {
  const auto value = Timestamp::from_timestamp(secs);
  if (!value) {
    throw std::logic_error("test instant out of range");
  }
  return *value;
}

// `NaiveDate::from_ymd_opt(...).unwrap()`.
eros::core::NaiveDate ymd(std::int32_t year, std::uint32_t month, std::uint32_t day) {
  const auto value = eros::core::NaiveDate::from_ymd_opt(year, month, day);
  if (!value) {
    throw std::logic_error("test date does not exist");
  }
  return *value;
}

// `text` read and printed again, or "rejected".
std::string reprint(std::string_view text) {
  const auto parsed = eros::core::parse_rfc3339(text);
  return parsed ? eros::core::format_rfc3339(*parsed) : "rejected";
}

// Whether the call is well formed for an argument of the value category `Source`. Each of these
// functions returns a view into its argument, so a temporary must be refused: it is gone before the
// view is read.
template <class Source>
constexpr bool kFieldsTake =
    requires(Source&& source) { eros::core::detail::Fields{std::forward<Source>(source)}; };
template <class Source>
constexpr bool kStringValueTakes =
    requires(Source&& source) { eros::core::detail::string_value(std::forward<Source>(source)); };
template <class Source>
constexpr bool kUnitVariantNameTakes = requires(Source&& source) {
  eros::core::detail::unit_variant_name(std::forward<Source>(source));
};
template <class Source>
constexpr bool kFindFieldTakes = requires(Source&& source) {
  eros::core::detail::find_field(std::forward<Source>(source), "x");
};

} // namespace

TEST_CASE("support::rfc3339 output follows chrono AutoSi with Z") {
  using eros::core::format_rfc3339;
  const Timestamp base = base_time();
  REQUIRE(format_rfc3339(base) == "2026-12-13T06:35:31Z");
  REQUIRE(format_rfc3339(base + Duration::microseconds(120'000)) == "2026-12-13T06:35:31.120Z");
  REQUIRE(format_rfc3339(base + Duration::microseconds(123'456)) == "2026-12-13T06:35:31.123456Z");
  REQUIRE(format_rfc3339(at("2026-12-13T06:35:31.000000100Z")) == "2026-12-13T06:35:31.000000100Z");
}

TEST_CASE("support::rfc3339 output before the epoch and at chrono's range ends") {
  using eros::core::format_rfc3339;
  const Timestamp epoch{};
  REQUIRE(format_rfc3339(epoch) == "1970-01-01T00:00:00Z");
  REQUIRE(format_rfc3339(epoch - Duration::microseconds(1)) == "1969-12-31T23:59:59.999999Z");
  REQUIRE(format_rfc3339(epoch - Duration::microseconds(1'500'000)) == "1969-12-31T23:59:58.500Z");
  REQUIRE(format_rfc3339(ymd_hms(-262143, 1, 1, 0, 0, 0)) == "-262143-01-01T00:00:00Z");
  REQUIRE(format_rfc3339(ymd_hms(262142, 12, 31, 23, 59, 59)) == "+262142-12-31T23:59:59Z");
}

TEST_CASE("support::rfc3339 input converts offsets to UTC") {
  using eros::core::parse_rfc3339;
  const Timestamp base = base_time();
  REQUIRE(parse_rfc3339("2026-12-13T06:35:31Z") == base);
  REQUIRE(parse_rfc3339("2026-12-13T14:35:31+08:00") == base);
  REQUIRE(parse_rfc3339("2026-12-13T01:05:31-05:30") == base);
  REQUIRE(parse_rfc3339("2026-12-13T06:35:31.5Z") == base + Duration::microseconds(500'000));
  REQUIRE(parse_rfc3339("2026-12-13T14:35:31.123456789+08:00") ==
          at("2026-12-13T06:35:31.123456789Z"));
  // chrono's offset scanner takes a lower-case zulu designator.
  REQUIRE(parse_rfc3339("2026-12-13T06:35:31z") == base);
  REQUIRE(parse_rfc3339("2026-12-13") == std::nullopt);
  REQUIRE(parse_rfc3339("not a date") == std::nullopt);
}

TEST_CASE("support::rfc3339 input accepts the relaxed forms chrono accepts") {
  using eros::core::parse_rfc3339;
  const Timestamp base = base_time();
  // A lower-case t or a space separates date and time.
  REQUIRE(parse_rfc3339("2026-12-13t06:35:31Z") == base);
  REQUIRE(parse_rfc3339("2026-12-13 06:35:31Z") == base);
  // Fields need no padding, and spaces may sit between components.
  REQUIRE(parse_rfc3339("2026-12-13T6:35:31Z") == base);
  REQUIRE(parse_rfc3339("2026-1-2T3:4:5Z") == ymd_hms(2026, 1, 2, 3, 4, 5));
  REQUIRE(parse_rfc3339("2026-  12-13T06:  35:31Z") == base);
  REQUIRE(parse_rfc3339("  2026-12-13T06:35:31Z  ") == base);
  // UTC stands for a zero offset, in any case.
  REQUIRE(parse_rfc3339("2026-12-13T06:35:31UTC") == base);
  REQUIRE(parse_rfc3339("2026-12-13T06:35:31 utc") == base);
  // The offset's colon is optional, and U+2212 is a minus sign.
  REQUIRE(parse_rfc3339("2026-12-13T14:35:31+0800") == base);
  REQUIRE(parse_rfc3339("2026-12-13T01:05:31\xE2\x88\x92"
                        "05:30") == base);
  // Fraction digits beyond the ninth are dropped, not rounded.
  REQUIRE(parse_rfc3339("2026-12-13T06:35:31.1234567899Z") == at("2026-12-13T06:35:31.123456789Z"));
  // A signed year takes any number of digits; an unsigned one takes four.
  REQUIRE(parse_rfc3339("+002026-12-13T06:35:31Z") == base);
}

TEST_CASE("support::rfc3339 input skips exactly the Unicode White_Space characters") {
  using eros::core::parse_rfc3339;
  const Timestamp base = base_time();
  for (const char* space : {
           " ",
           "\t",
           "\v",
           "\xC2\x85",
           "\xC2\xA0",
           "\xE1\x9A\x80",
           "\xE2\x80\x80",
           "\xE2\x80\x8A",
           "\xE2\x80\xA8",
           "\xE2\x80\xA9",
           "\xE2\x80\xAF",
           "\xE2\x81\x9F",
           "\xE3\x80\x80",
       }) {
    REQUIRE(parse_rfc3339(std::format("{0}2026-12-13T06:35:31Z{0}", space)) == base);
    REQUIRE(parse_rfc3339(std::format("2026-12-13T06:35:31{}Z", space)) == base);
  }
  // The code points next to the White_Space ones are not white space, and a sequence cut off by
  // the end of the text is no character at all.
  for (const char* other : {
           "\xC2\x84",
           "\xC2\xA1",
           "\xE1\x9A\x81",
           "\xE1\xA0\x8E",
           "\xE2\x80\x8B",
           "\xE2\x80\xAA",
           "\xE2\x81\x9E",
           "\xE3\x80\x81",
           "\xE2\x80",
           "\xE3",
       }) {
    REQUIRE(parse_rfc3339(std::format("2026-12-13T06:35:31Z{}", other)) == std::nullopt);
    REQUIRE(parse_rfc3339(std::format("{}2026-12-13T06:35:31Z", other)) == std::nullopt);
  }
}

TEST_CASE("support::rfc3339 input rejects what chrono rejects") {
  using eros::core::parse_rfc3339;
  for (const std::string_view text : {
           "",
           "2026-12-13T06:35:31",        // no offset
           "2026-12-13T06:35:31+08",     // no offset minutes
           "2026-12-13T06:35:31+8:00",   // one-digit offset hours
           "2026-12-13T06:35:31+08:60",  // offset minutes beyond 59
           "2026-12-13T06:35:31+24:00",  // offset of a day or more
           "2026-12-13T06:35:31.Z",      // fraction without digits
           "2026-12-13T06:35:31Zjunk",   // trailing text
           "2026-12-13T06:35:31ZZ",      // trailing text
           "2026-13-13T06:35:31Z",       // month 13
           "2026-00-13T06:35:31Z",       // month 0
           "2026-02-30T06:35:31Z",       // no such day
           "2025-02-29T06:35:31Z",       // not a leap year
           "2026-12-13T24:00:00Z",       // hour 24
           "2026-12-13T06:60:00Z",       // minute 60
           "2026-12-13T06:35:61Z",       // second 61
           "2026-12-13\tT06:35:31Z",     // a tab is not a separator
           "2026-12-13T06-35-31Z",       // wrong time separators
           "2026/12/13T06:35:31Z",       // wrong date separators
           "20261213T063531Z",           // basic format
           "2026-12-13T06:35:31+08:00x", // trailing text after an offset
       }) {
    INFO(text);
    REQUIRE(parse_rfc3339(text) == std::nullopt);
  }
}

TEST_CASE("support::rfc3339 reads and prints chrono's whole date range") {
  // chrono's MIN_UTC and MAX_UTC, and one past each.
  REQUIRE(reprint("-262143-01-01T00:00:00Z") == "-262143-01-01T00:00:00Z");
  REQUIRE(reprint("+262142-12-31T23:59:59.999999999Z") == "+262142-12-31T23:59:59.999999999Z");
  REQUIRE(reprint("-262144-12-31T23:59:59.999999999Z") == "rejected");
  REQUIRE(reprint("+262143-01-01T00:00:00Z") == "rejected");
  // The offset may not carry the instant past either end.
  REQUIRE(reprint("-262143-01-01T00:01:00+00:01") == "-262143-01-01T00:00:00Z");
  REQUIRE(reprint("-262143-01-01T00:00:00+00:01") == "rejected");
  REQUIRE(reprint("+262142-12-31T23:58:59.5-00:01") == "+262142-12-31T23:59:59.500Z");
  REQUIRE(reprint("+262142-12-31T23:59:59-00:01") == "rejected");
  // Years 0000 to 9999 print with four digits, the others with a sign and at least four.
  REQUIRE(reprint("0001-01-01T00:00:00Z") == "0001-01-01T00:00:00Z");
  REQUIRE(reprint("0000-01-01T00:00:00Z") == "0000-01-01T00:00:00Z");
  REQUIRE(reprint("-0000-01-01T00:00:00Z") == "0000-01-01T00:00:00Z");
  REQUIRE(reprint("-0001-12-31T23:59:59Z") == "-0001-12-31T23:59:59Z");
  REQUIRE(reprint("-0004-02-29T12:00:00Z") == "-0004-02-29T12:00:00Z");
  REQUIRE(reprint("-0100-02-29T12:00:00Z") == "rejected");
  REQUIRE(reprint("-0400-02-29T12:00:00Z") == "-0400-02-29T12:00:00Z");
  REQUIRE(reprint("9999-12-31T23:59:59.999999999Z") == "9999-12-31T23:59:59.999999999Z");
  REQUIRE(reprint("+09999-12-31T23:59:59Z") == "9999-12-31T23:59:59Z");
  REQUIRE(reprint("+10000-01-01T00:00:00Z") == "+10000-01-01T00:00:00Z");
  REQUIRE(reprint("10000-01-01T00:00:00Z") == "rejected");
  REQUIRE(reprint("-2026-12-13T06:35:31Z") == "-2026-12-13T06:35:31Z");
  REQUIRE(reprint("+200000-02-29T00:00:00Z") == "+200000-02-29T00:00:00Z");
  REQUIRE(reprint("+200001-02-29T00:00:00Z") == "rejected");
  REQUIRE(reprint("+99999999999999-12-13T06:35:31Z") == "rejected");
  // A 64-bit nanosecond clock's ends are ordinary instants.
  REQUIRE(reprint("1677-09-21T00:12:43.145224191Z") == "1677-09-21T00:12:43.145224191Z");
  REQUIRE(reprint("2262-04-11T23:47:16.854775808Z") == "2262-04-11T23:47:16.854775808Z");
}

TEST_CASE("support::rfc3339 keeps a leap second as second 60") {
  REQUIRE(reprint("2016-12-31T23:59:60Z") == "2016-12-31T23:59:60Z");
  REQUIRE(reprint("2016-12-31T23:59:60.5Z") == "2016-12-31T23:59:60.500Z");
  REQUIRE(reprint("2016-12-31T23:59:60.000000001Z") == "2016-12-31T23:59:60.000000001Z");
  REQUIRE(reprint("2016-12-31T23:59:60.999999999Z") == "2016-12-31T23:59:60.999999999Z");
  REQUIRE(reprint("2016-12-31T23:59:60.123456Z") == "2016-12-31T23:59:60.123456Z");
  // Any minute may end in one, and an offset moves it with its minute.
  REQUIRE(reprint("2016-12-31T12:34:60.75Z") == "2016-12-31T12:34:60.750Z");
  REQUIRE(reprint("2017-01-01T00:59:60.5+01:00") == "2016-12-31T23:59:60.500Z");
  REQUIRE(reprint("2016-12-31T23:59:60-05:30") == "2017-01-01T05:29:60Z");
  REQUIRE(reprint("2016-12-31T23:59:60+23:59") == "2016-12-31T00:00:60Z");
  // The last second of chrono's range may be one too.
  REQUIRE(reprint("+262142-12-31T23:59:60.999999999Z") == "+262142-12-31T23:59:60.999999999Z");
  REQUIRE(reprint("-262143-01-01T00:00:60Z") == "-262143-01-01T00:00:60Z");
  REQUIRE(reprint("2016-12-31T23:59:61Z") == "rejected");
}

TEST_CASE(
    "support::rfc3339 prints the shortest of 3, 6 or 9 fraction digits for each input width") {
  REQUIRE(reprint("2026-12-13T06:35:31Z") == "2026-12-13T06:35:31Z");
  REQUIRE(reprint("2026-12-13T06:35:31.1Z") == "2026-12-13T06:35:31.100Z");
  REQUIRE(reprint("2026-12-13T06:35:31.12Z") == "2026-12-13T06:35:31.120Z");
  REQUIRE(reprint("2026-12-13T06:35:31.123Z") == "2026-12-13T06:35:31.123Z");
  REQUIRE(reprint("2026-12-13T06:35:31.1234Z") == "2026-12-13T06:35:31.123400Z");
  REQUIRE(reprint("2026-12-13T06:35:31.12345Z") == "2026-12-13T06:35:31.123450Z");
  REQUIRE(reprint("2026-12-13T06:35:31.123456Z") == "2026-12-13T06:35:31.123456Z");
  REQUIRE(reprint("2026-12-13T06:35:31.1234567Z") == "2026-12-13T06:35:31.123456700Z");
  REQUIRE(reprint("2026-12-13T06:35:31.12345678Z") == "2026-12-13T06:35:31.123456780Z");
  REQUIRE(reprint("2026-12-13T06:35:31.123456789Z") == "2026-12-13T06:35:31.123456789Z");
  REQUIRE(reprint("2026-12-13T06:35:31.1234567891Z") == "2026-12-13T06:35:31.123456789Z");
  REQUIRE(reprint("2026-12-13T06:35:31.123456789123Z") == "2026-12-13T06:35:31.123456789Z");
  REQUIRE(reprint("2026-12-13T06:35:31.000000100Z") == "2026-12-13T06:35:31.000000100Z");
  REQUIRE(reprint("2026-12-13T06:35:31.120Z") == "2026-12-13T06:35:31.120Z");
}

TEST_CASE("support::rfc3339 round-trips every precision") {
  using eros::core::format_rfc3339;
  using eros::core::parse_rfc3339;
  const Timestamp base = base_time();
  for (const Timestamp t : {
           base,
           base + Duration::microseconds(1),
           base + Duration::microseconds(120'000),
           base + Duration::microseconds(123'456),
           at("2026-12-13T06:35:31.123456789Z"),
           Timestamp{},
           Timestamp{} - Duration::microseconds(1),
           at("-262143-01-01T00:00:00Z"),
           at("+262142-12-31T23:59:59.999999999Z"),
           at("2016-12-31T23:59:60.5Z"),
           at("+262142-12-31T23:59:60.999999999Z"),
       }) {
    REQUIRE(parse_rfc3339(format_rfc3339(t)) == t);
  }
}

TEST_CASE("support::timestamp json round-trips as a string") {
  const Timestamp value = base_time() + Duration::microseconds(123'000);
  const Json j = value;
  REQUIRE(j.dump() == "\"2026-12-13T06:35:31.123Z\"");
  REQUIRE(j.get<Timestamp>() == value);
  REQUIRE(Json("2026-12-13T14:35:31.123+08:00").get<Timestamp>() == value);
  REQUIRE(Json(Json("2016-12-31T23:59:60.5Z").get<Timestamp>()).dump() ==
          "\"2016-12-31T23:59:60.500Z\"");
  REQUIRE(Json(Json("+10000-01-01T00:00:00Z").get<Timestamp>()).dump() ==
          "\"+10000-01-01T00:00:00Z\"");
  REQUIRE_THROWS_AS(Json(42).get<Timestamp>(), Json::exception);
  REQUIRE_THROWS_AS(Json(nullptr).get<Timestamp>(), Json::exception);
  REQUIRE_THROWS_AS(Json("2026-12-13").get<Timestamp>(), Json::exception);
  REQUIRE_THROWS_AS(Json("+262143-01-01T00:00:00Z").get<Timestamp>(), Json::exception);
}

TEST_CASE("support::utc_now reads the system clock") {
  using namespace std::chrono;
  const auto micros = [] {
    return duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
  };
  const std::int64_t before = micros();
  const std::int64_t now = eros::core::utc_now().timestamp_micros();
  const std::int64_t after = micros();
  REQUIRE(before <= now);
  REQUIRE(now <= after);
}

TEST_CASE("support::with_ymd_and_hms takes what chrono takes") {
  using eros::core::format_rfc3339;
  REQUIRE(format_rfc3339(ymd_hms(2026, 1, 29, 8, 0, 0)) == "2026-01-29T08:00:00Z");
  REQUIRE(format_rfc3339(ymd_hms(0, 1, 1, 0, 0, 0)) == "0000-01-01T00:00:00Z");
  REQUIRE(Timestamp::with_ymd_and_hms(2026, 2, 30, 0, 0, 0) == std::nullopt);
  REQUIRE(Timestamp::with_ymd_and_hms(2026, 13, 1, 0, 0, 0) == std::nullopt);
  REQUIRE(Timestamp::with_ymd_and_hms(2026, 10, 15, 24, 0, 0) == std::nullopt);
  REQUIRE(Timestamp::with_ymd_and_hms(2026, 10, 15, 12, 60, 0) == std::nullopt);
  // No leap second here.
  REQUIRE(Timestamp::with_ymd_and_hms(2026, 12, 31, 23, 59, 60) == std::nullopt);
  REQUIRE(Timestamp::with_ymd_and_hms(262143, 1, 1, 0, 0, 0) == std::nullopt);
  REQUIRE(Timestamp::with_ymd_and_hms(-262144, 12, 31, 0, 0, 0) == std::nullopt);
}

TEST_CASE("support::timestamp_micros and month follow chrono") {
  REQUIRE(at("-262143-01-01T00:00:00Z").timestamp_micros() == -8'334'601'228'800'000'000);
  REQUIRE(at("+262142-12-31T23:59:59.999999999Z").timestamp_micros() == 8'210'266'876'799'999'999);
  REQUIRE(at("1969-12-31T23:59:59.5Z").timestamp_micros() == -500'000);
  REQUIRE(at("1677-09-21T00:12:43.145224191Z").timestamp_micros() == -9'223'372'036'854'776);
  // A leap second reads as the second after it.
  REQUIRE(at("2016-12-31T23:59:60.5Z").timestamp_micros() == 1'483'228'800'500'000);
  REQUIRE(at("2017-01-01T00:00:00.5Z").timestamp_micros() == 1'483'228'800'500'000);
  REQUIRE(at("+262142-12-31T23:59:60.999999999Z").timestamp_micros() == 8'210'266'876'800'999'999);
  REQUIRE(at("-0001-12-31T23:59:59Z").month() == 12);
  REQUIRE(at("2026-10-15T12:00:00Z").month() == 10);
  REQUIRE(at("+262142-04-19T16:20:21Z").month() == 4);
  REQUIRE(at("-262143-02-14T02:34:09Z").month() == 2);
}

TEST_CASE("support::leap second orders after its minute and before the next") {
  const Timestamp leap = at("2016-12-31T23:59:60Z");
  const Timestamp half = at("2016-12-31T23:59:60.5Z");
  const Timestamp next = at("2017-01-01T00:00:00Z");
  REQUIRE(at("2016-12-31T23:59:59.5Z") < leap);
  REQUIRE(leap < half);
  REQUIRE(half < next);
  REQUIRE(leap != next);
  REQUIRE(at("2017-01-01T00:59:60+01:00") == leap);
}

TEST_CASE("support::leap second plus or minus a duration follows chrono") {
  using eros::core::format_rfc3339;
  const Timestamp leap = at("2016-12-31T23:59:60Z");
  REQUIRE(leap + Duration{} == leap);
  REQUIRE(format_rfc3339(leap + Duration::seconds(1)) == "2017-01-01T00:00:00Z");
  REQUIRE(format_rfc3339(leap - Duration::seconds(1)) == "2016-12-31T23:59:59Z");
  REQUIRE(format_rfc3339(leap + Duration::microseconds(500'000)) == "2016-12-31T23:59:60.500Z");
  REQUIRE(format_rfc3339(leap - Duration::microseconds(500'000)) == "2016-12-31T23:59:59.500Z");
  REQUIRE(format_rfc3339(leap + Duration::microseconds(1)) == "2016-12-31T23:59:60.000001Z");
  REQUIRE(format_rfc3339(leap - Duration::microseconds(1)) == "2016-12-31T23:59:59.999999Z");
  REQUIRE(format_rfc3339(leap + Duration::minutes(1)) == "2017-01-01T00:00:59Z");
  REQUIRE(format_rfc3339(leap - Duration::minutes(1)) == "2016-12-31T23:59:00Z");
  REQUIRE(format_rfc3339(leap + Duration::days(1)) == "2017-01-01T23:59:59Z");
  REQUIRE(format_rfc3339(leap - Duration::days(1)) == "2016-12-31T00:00:00Z");
  const Timestamp half = at("2016-12-31T23:59:60.5Z");
  REQUIRE(format_rfc3339(half + Duration::microseconds(300'000)) == "2016-12-31T23:59:60.800Z");
  REQUIRE(format_rfc3339(half - Duration::microseconds(300'000)) == "2016-12-31T23:59:60.200Z");
  REQUIRE(format_rfc3339(half + Duration::microseconds(500'000)) == "2017-01-01T00:00:00Z");
  REQUIRE(format_rfc3339(half + Duration::seconds(1)) == "2017-01-01T00:00:00.500Z");
  REQUIRE(format_rfc3339(at("2016-12-31T23:59:60.999999999Z") + Duration::microseconds(1)) ==
          "2017-01-01T00:00:00.000000999Z");
}

TEST_CASE("support::leap second differences follow chrono") {
  const Timestamp leap = at("2016-12-31T23:59:60Z");
  const Timestamp half = at("2016-12-31T23:59:60.5Z");
  REQUIRE(leap - at("2016-12-31T23:59:59Z") == Duration::seconds(1));
  REQUIRE(leap - at("2016-12-31T23:59:59.5Z") == Duration::microseconds(500'000));
  REQUIRE(half - leap == Duration::microseconds(500'000));
  REQUIRE(leap - half == Duration::microseconds(-500'000));
  // A leap second counts as a second of its own against an instant whose time of day is later,
  // whatever the date; against an earlier time of day, early the next day included, it does not.
  REQUIRE(at("2016-12-31T12:35:00Z") - at("2016-12-31T12:34:60Z") == Duration::seconds(1));
  REQUIRE(at("2016-12-31T12:34:60Z") - at("2016-12-31T12:35:00Z") == Duration::seconds(-1));
  REQUIRE(leap - at("2016-12-31T12:34:60Z") == Duration::seconds(41'101));
  REQUIRE(leap - at("2016-12-31T12:35:00Z") == Duration::seconds(41'100));
  REQUIRE(at("2017-01-01T00:00:00Z") - leap == Duration{});
  REQUIRE(leap - at("2017-01-01T00:00:00Z") == Duration{});
  REQUIRE(at("2017-01-01T00:00:01Z") - leap == Duration::seconds(1));
}

TEST_CASE("support::timestamp difference spans chrono's whole range") {
  const Timestamp min = at("-262143-01-01T00:00:00Z");
  const Timestamp max = at("+262142-12-31T23:59:59.999999999Z");
  const Duration span = max - min;
  REQUIRE(span.num_minutes() == 275'747'801'759);
  REQUIRE((min - max).num_minutes() == -275'747'801'759);
  REQUIRE(min + span == max);
  REQUIRE(max - span == min);
  // Far more than the 292 years a 64-bit nanosecond count spans.
  REQUIRE(
      (at("2262-04-11T23:47:16.854775807Z") - at("1677-09-21T00:12:43.145224192Z")).num_minutes() ==
      307'445'734);
  REQUIRE((at("0001-01-01T00:00:00Z") - at("9999-12-31T23:59:59.999999999Z")).num_minutes() ==
          -5'258'964'959);
}

TEST_CASE("support::timestamp arithmetic past chrono's range throws chrono's message") {
  using eros::core::format_rfc3339;
  const Timestamp min = at("-262143-01-01T00:00:00Z");
  const Timestamp max = at("+262142-12-31T23:59:59.999999999Z");
  REQUIRE_THROWS_WITH(max + Duration::microseconds(1), "`DateTime + TimeDelta` overflowed");
  REQUIRE_THROWS_WITH(min + Duration::seconds(-1), "`DateTime + TimeDelta` overflowed");
  REQUIRE_THROWS_WITH(min - Duration::microseconds(1), "`DateTime - TimeDelta` overflowed");
  REQUIRE_THROWS_WITH(max - Duration::days(-1), "`DateTime - TimeDelta` overflowed");
  REQUIRE(format_rfc3339(min + Duration::days(191'000'000)) == "+260797-03-29T00:00:00Z");
  REQUIRE(format_rfc3339(max - Duration::days(191'000'000)) == "-260798-10-05T23:59:59.999999999Z");
  // A leap second on chrono's last day stays within reach of its own fraction only.
  const Timestamp last_leap = at("+262142-12-31T23:59:60Z");
  REQUIRE(format_rfc3339(last_leap + Duration::microseconds(1)) ==
          "+262142-12-31T23:59:60.000001Z");
  REQUIRE_THROWS_WITH(last_leap + Duration::seconds(1), "`DateTime + TimeDelta` overflowed");
  REQUIRE(format_rfc3339(last_leap - Duration::days(1)) == "+262142-12-31T00:00:00Z");
}

TEST_CASE("support::from_timestamp and timestamp read whole seconds as chrono") {
  using eros::core::format_rfc3339;
  REQUIRE(Timestamp::from_timestamp(0) == Timestamp{});
  REQUIRE(format_rfc3339(from_secs(-1)) == "1969-12-31T23:59:59Z");
  REQUIRE(format_rfc3339(from_secs(-8'334'601'228'800)) == "-262143-01-01T00:00:00Z");
  REQUIRE(format_rfc3339(from_secs(8'210'266'876'799)) == "+262142-12-31T23:59:59Z");
  REQUIRE(Timestamp::from_timestamp(-8'334'601'228'801) == std::nullopt);
  REQUIRE(Timestamp::from_timestamp(8'210'266'876'800) == std::nullopt);
  REQUIRE(Timestamp::from_timestamp(std::numeric_limits<std::int64_t>::min()) == std::nullopt);
  REQUIRE(at("1969-12-31T23:59:59.5Z").timestamp() == -1);
  REQUIRE(at("-262143-01-01T00:00:00Z").timestamp() == -8'334'601'228'800);
  // A leap second reads as the second it extends.
  REQUIRE(at("2016-12-31T23:59:60.5Z").timestamp() == 1'483'228'799);
}

TEST_CASE("support::naive date takes the dates chrono takes") {
  using eros::core::NaiveDate;
  REQUIRE(NaiveDate::from_ymd_opt(2024, 2, 29).has_value());
  REQUIRE(NaiveDate::from_ymd_opt(2023, 2, 29) == std::nullopt);
  REQUIRE(NaiveDate::from_ymd_opt(2026, 13, 1) == std::nullopt);
  REQUIRE(NaiveDate::from_ymd_opt(2026, 4, 31) == std::nullopt);
  REQUIRE(NaiveDate::from_ymd_opt(2026, 4, 0) == std::nullopt);
  REQUIRE(NaiveDate::from_ymd_opt(-262'143, 1, 1).has_value());
  REQUIRE(NaiveDate::from_ymd_opt(-262'144, 12, 31) == std::nullopt);
  REQUIRE(NaiveDate::from_ymd_opt(262'142, 12, 31).has_value());
  REQUIRE(NaiveDate::from_ymd_opt(262'143, 1, 1) == std::nullopt);
  const NaiveDate date = ymd(2005, 9, 10);
  REQUIRE(date.year() == 2005);
  REQUIRE(date.month() == 9);
  REQUIRE(date.day() == 10);
}

TEST_CASE("support::naive date counts epoch days as chrono") {
  using eros::core::NaiveDate;
  REQUIRE(NaiveDate::from_epoch_days(0) == NaiveDate::from_ymd_opt(1970, 1, 1));
  REQUIRE(NaiveDate{} == NaiveDate::from_ymd_opt(1970, 1, 1));
  REQUIRE(NaiveDate::from_epoch_days(-1) == NaiveDate::from_ymd_opt(1969, 12, 31));
  REQUIRE(NaiveDate::from_epoch_days(-719'162) == NaiveDate::from_ymd_opt(1, 1, 1));
  REQUIRE(NaiveDate::from_epoch_days(13'036) == NaiveDate::from_ymd_opt(2005, 9, 10));
  REQUIRE(NaiveDate::from_epoch_days(100'000'000) == std::nullopt);
  REQUIRE(NaiveDate::from_epoch_days(-100'000'000) == std::nullopt);
  REQUIRE(NaiveDate::from_epoch_days(std::numeric_limits<std::int32_t>::max()) == std::nullopt);
  REQUIRE(ymd(2005, 9, 10).to_epoch_days() == 13'036);
  REQUIRE(ymd(-262'143, 1, 1).to_epoch_days() == -96'465'292);
  REQUIRE(NaiveDate::from_epoch_days(-96'465'293) == std::nullopt);
}

TEST_CASE("support::naive date prints chrono's Display") {
  using eros::core::NaiveDate;
  const auto text = [](std::int32_t year, std::uint32_t month, std::uint32_t day) {
    return ymd(year, month, day).to_string();
  };
  REQUIRE(text(2026, 3, 8) == "2026-03-08");
  REQUIRE(text(5, 1, 1) == "0005-01-01");
  REQUIRE(text(0, 6, 15) == "0000-06-15");
  REQUIRE(text(9999, 12, 31) == "9999-12-31");
  REQUIRE(text(-1, 6, 15) == "-0001-06-15");
  REQUIRE(text(10'000, 1, 1) == "+10000-01-01");
  REQUIRE(text(-262'143, 1, 1) == "-262143-01-01");
  REQUIRE(text(262'142, 12, 31) == "+262142-12-31");
}

TEST_CASE("support::naive date adds and subtracts days as chrono") {
  REQUIRE(ymd(2022, 2, 20).checked_sub_days(6) == ymd(2022, 2, 14));
  REQUIRE(ymd(2022, 2, 20).checked_add_days(9) == ymd(2022, 3, 1));
  REQUIRE(ymd(2024, 2, 28).checked_add_days(1) == ymd(2024, 2, 29));
  REQUIRE(ymd(2022, 7, 31).checked_add_days(1'000'000'000'000) == std::nullopt);
  REQUIRE(ymd(2022, 7, 31).checked_sub_days(1'000'000'000'000) == std::nullopt);
  REQUIRE(ymd(262'142, 12, 31).checked_add_days(1) == std::nullopt);
  REQUIRE(ymd(-262'143, 1, 1).checked_sub_days(1) == std::nullopt);
  REQUIRE(ymd(-262'143, 1, 1).checked_add_days(191'491'528) == ymd(262'142, 12, 31));
  REQUIRE(ymd(2014, 1, 1).signed_duration_since(ymd(2010, 1, 1)) == Duration::days(1'461));
  REQUIRE(ymd(2014, 1, 1).signed_duration_since(ymd(1614, 1, 1)) ==
          Duration::days((365 * 400) + 97));
  REQUIRE(ymd(2010, 1, 1).signed_duration_since(ymd(2014, 1, 1)).num_days() == -1'461);
  REQUIRE(ymd(2026, 3, 8) < ymd(2026, 3, 9));
}

TEST_CASE("support::duration factories and order follow chrono's TimeDelta") {
  constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
  constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();
  REQUIRE(Duration::days(106'751'991'167).num_minutes() == 153'722'867'280'480);
  REQUIRE_THROWS_WITH(Duration::days(106'751'991'168), "TimeDelta::days out of bounds");
  REQUIRE_THROWS_WITH(Duration::days(-106'751'991'168), "TimeDelta::days out of bounds");
  REQUIRE_THROWS_WITH(Duration::days(kMax), "TimeDelta::days out of bounds");
  REQUIRE(Duration::hours(2'562'047'788'015).num_minutes() == 153'722'867'280'900);
  REQUIRE_THROWS_WITH(Duration::hours(2'562'047'788'016), "TimeDelta::hours out of bounds");
  REQUIRE(Duration::minutes(-153'722'867'280'912).num_minutes() == -153'722'867'280'912);
  REQUIRE_THROWS_WITH(Duration::minutes(-153'722'867'280'913), "TimeDelta::minutes out of bounds");
  REQUIRE(Duration::seconds(9'223'372'036'854'775).num_minutes() == 153'722'867'280'912);
  REQUIRE_THROWS_WITH(Duration::seconds(9'223'372'036'854'776), "TimeDelta::seconds out of bounds");
  REQUIRE_THROWS_WITH(Duration::seconds(-9'223'372'036'854'776),
                      "TimeDelta::seconds out of bounds");
  REQUIRE(Duration::microseconds(kMax).num_minutes() == 153'722'867'280);
  REQUIRE(Duration::microseconds(kMin).num_minutes() == -153'722'867'280);
  // Whole minutes truncate toward zero.
  REQUIRE(Duration::microseconds(-60'000'001).num_minutes() == -1);
  REQUIRE(Duration::seconds(-59).num_minutes() == 0);
  // So do whole days.
  REQUIRE(Duration::days(106'751'991'167).num_days() == 106'751'991'167);
  REQUIRE(Duration::hours(-47).num_days() == -1);
  REQUIRE(Duration::microseconds(-86'400'000'001).num_days() == -1);
  REQUIRE(Duration::microseconds(-86'399'999'999).num_days() == 0);
  REQUIRE(Duration::hours(24) == Duration::days(1));
  REQUIRE(Duration::microseconds(-1) < Duration{});
  REQUIRE(Duration::microseconds(999'999) < Duration::seconds(1));
  REQUIRE(Duration::microseconds(-1'500'000) < Duration::seconds(-1));
}

TEST_CASE("support::duration num_microseconds truncates toward zero as chrono's") {
  constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
  constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();
  REQUIRE(Duration::microseconds(kMax).num_microseconds() == kMax);
  REQUIRE(Duration::microseconds(kMin).num_microseconds() == kMin);
  REQUIRE(Duration::microseconds(-1'500'000).num_microseconds() == -1'500'000);
  REQUIRE(Duration::seconds(9'223'372'036'854).num_microseconds() == 9'223'372'036'854'000'000);
  REQUIRE(Duration::seconds(9'223'372'036'855).num_microseconds() == std::nullopt);
  REQUIRE(Duration::seconds(-9'223'372'036'855).num_microseconds() == std::nullopt);
  // Half a microsecond either side of an instant rounds toward zero, not down.
  const Timestamp at_second = at("2000-01-01T00:00:00Z");
  REQUIRE((at("1999-12-31T23:59:59.9999995Z") - at_second).num_microseconds() == 0);
  REQUIRE((at("2000-01-01T00:00:00.0000005Z") - at_second).num_microseconds() == 0);
  REQUIRE((at("1999-12-31T23:59:59.9999985Z") - at_second).num_microseconds() == -1);
}

TEST_CASE("support::uuid parses the forms uuid 1.26 accepts and prints hyphenated lowercase") {
  const std::string canonical = "67e55044-10b1-426f-9247-bb680e5fe0c8";
  const Uuid expected = uuid(canonical);
  REQUIRE(expected.to_string() == canonical);
  for (const std::string_view text : {
           "67e55044-10b1-426f-9247-bb680e5fe0c8",
           "67E55044-10B1-426F-9247-BB680E5FE0C8",
           "67e5504410b1426f9247bb680e5fe0c8",
           "{67e55044-10b1-426f-9247-bb680e5fe0c8}",
           "urn:uuid:67e55044-10b1-426f-9247-bb680e5fe0c8",
       }) {
    INFO(text);
    REQUIRE(Uuid::parse(text) == expected);
  }
  for (const std::string_view text : {
           "67e55044-10b1-426f-9247-bb680e5fe0c",
           "67e55044x10b1-426f-9247-bb680e5fe0c8",
           "",
           "67e5504410b1426f9247bb680e5fe0cg",
           "67e55044-10b1-426f-9247-bb680e5fe0cg",
           "67e55044-10b1-426f-9247-bb680e5fe0c8}",
           "{67e55044-10b1-426f-9247-bb680e5fe0c8",
           "{67e5504410b1426f9247bb680e5fe0c8}",
           "[67e55044-10b1-426f-9247-bb680e5fe0c8]",
           "URN:UUID:67e55044-10b1-426f-9247-bb680e5fe0c8",
           "urn:uuid:67e5504410b1426f9247bb680e5fe0c8",
           "urn:uid:67e55044-10b1-426f-9247-bb680e5fe0c8",
           " 67e55044-10b1-426f-9247-bb680e5fe0c8",
           "67e55044-10b1-426f-9247-bb680e5fe0c8 ",
           "67e55044-10b1-426f-9247-bb680e5fe0c88",
       }) {
    INFO(text);
    REQUIRE(Uuid::parse(text) == std::nullopt);
  }
  REQUIRE(Uuid::nil().to_string() == "00000000-0000-0000-0000-000000000000");
  REQUIRE(Uuid::parse("00000000000000000000000000000000") == Uuid::nil());

  const Json j = expected;
  REQUIRE(j.is_string());
  REQUIRE(j.dump() == "\"67e55044-10b1-426f-9247-bb680e5fe0c8\"");
  REQUIRE(j.get<Uuid>() == expected);
  REQUIRE(Json("{67E55044-10B1-426F-9247-BB680E5FE0C8}").get<Uuid>() == expected);
  REQUIRE_THROWS_AS(Json("not a uuid").get<Uuid>(), Json::exception);
  REQUIRE_THROWS_AS(Json(7).get<Uuid>(), Json::exception);
  REQUIRE_THROWS_AS(Json(nullptr).get<Uuid>(), Json::exception);
}

TEST_CASE("support::uuid converts to and from its 16 bytes in order") {
  const Uuid id = uuid("67e55044-10b1-426f-9247-bb680e5fe0c8");
  const std::array<std::uint8_t, 16> bytes{
      0x67, 0xe5, 0x50, 0x44, 0x10, 0xb1, 0x42, 0x6f,
      0x92, 0x47, 0xbb, 0x68, 0x0e, 0x5f, 0xe0, 0xc8,
  };
  REQUIRE(id.as_bytes() == bytes);
  REQUIRE(Uuid::from_bytes(bytes) == id);
  REQUIRE(Uuid::from_bytes({}) == Uuid::nil());
}

TEST_CASE("support::uuid orders by bytes") {
  const Uuid low = uuid("00000000-0000-0000-0000-000000000001");
  const Uuid high = uuid("01000000-0000-0000-0000-000000000000");
  REQUIRE(Uuid::nil() < low);
  REQUIRE(low < high);
  REQUIRE(high != low);
}

TEST_CASE("support::wrapping_add wraps as Rust's wrapping_add does") {
  using eros::core::wrapping_add;
  constexpr auto kMax32 = std::numeric_limits<std::int32_t>::max();
  constexpr auto kMin32 = std::numeric_limits<std::int32_t>::min();
  constexpr auto kMax64 = std::numeric_limits<std::int64_t>::max();
  constexpr auto kMin64 = std::numeric_limits<std::int64_t>::min();
  static_assert(wrapping_add(kMax32, 1) == kMin32);
  static_assert(wrapping_add(kMin32, -1) == kMax32);
  static_assert(wrapping_add(kMax64, std::int64_t{59}) == kMin64 + 58);
  REQUIRE(wrapping_add(kMax32, kMax32) == -2);
  REQUIRE(wrapping_add(kMin32, kMin32) == 0);
  REQUIRE(wrapping_add(kMax64, std::int64_t{1}) == kMin64);
  REQUIRE(wrapping_add(kMin64, std::int64_t{-1}) == kMax64);
  REQUIRE(wrapping_add(std::int8_t{127}, std::int8_t{1}) == -128);
  REQUIRE(wrapping_add(std::int8_t{-128}, std::int8_t{-1}) == 127);
  REQUIRE(wrapping_add(std::int16_t{32767}, std::int16_t{1}) == -32768);
  // No wrap: an ordinary sum is an ordinary sum.
  REQUIRE(wrapping_add(40, 2) == 42);
  REQUIRE(wrapping_add(std::int64_t{-5}, std::int64_t{3}) == -2);
  REQUIRE(wrapping_add(kMax32, -1) == kMax32 - 1);
}

TEST_CASE("support::saturating_cast matches Rust as") {
  using eros::core::saturating_cast;
  REQUIRE(saturating_cast<std::uint8_t>(300.7) == 255);
  REQUIRE(saturating_cast<std::uint8_t>(-1.0) == 0);
  REQUIRE(saturating_cast<std::uint8_t>(-0.5) == 0);
  REQUIRE(saturating_cast<std::uint8_t>(kNan) == 0);
  REQUIRE(saturating_cast<std::uint8_t>(2.9) == 2);
  REQUIRE(saturating_cast<std::uint8_t>(255.9) == 255);
  REQUIRE(saturating_cast<std::int32_t>(-2.9) == -2);
  REQUIRE(saturating_cast<std::int32_t>(1e300) == std::numeric_limits<std::int32_t>::max());
  REQUIRE(saturating_cast<std::int32_t>(-1e300) == std::numeric_limits<std::int32_t>::min());
  REQUIRE(saturating_cast<std::int32_t>(2147483647.9) == std::numeric_limits<std::int32_t>::max());
  REQUIRE(saturating_cast<std::int32_t>(-2147483648.9) == std::numeric_limits<std::int32_t>::min());
  REQUIRE(saturating_cast<std::int64_t>(kInf) == std::numeric_limits<std::int64_t>::max());
  REQUIRE(saturating_cast<std::int64_t>(-kInf) == std::numeric_limits<std::int64_t>::min());
  REQUIRE(saturating_cast<std::int64_t>(9223372036854775807.0) ==
          std::numeric_limits<std::int64_t>::max());
  REQUIRE(saturating_cast<std::int64_t>(-9223372036854775808.0) ==
          std::numeric_limits<std::int64_t>::min());
  REQUIRE(saturating_cast<std::uint64_t>(1.8446744073709552e19) ==
          std::numeric_limits<std::uint64_t>::max());
  REQUIRE(saturating_cast<std::uint64_t>(18446744073709549568.0) == 18446744073709549568ULL);
  REQUIRE(saturating_cast<std::uint64_t>(kNan) == 0);
  REQUIRE(saturating_cast<std::uint64_t>(-kInf) == 0);
}

TEST_CASE("support::read_value refuses types that get<T>() would read more leniently than serde") {
  using eros::core::detail::ReadsLeniently;
  static_assert(ReadsLeniently<float>);
  static_assert(ReadsLeniently<long double>);
  static_assert(ReadsLeniently<std::vector<std::uint8_t>>);
  static_assert(ReadsLeniently<std::array<std::int64_t, 2>>);
  static_assert(!ReadsLeniently<double>);
  static_assert(!ReadsLeniently<bool>);
  static_assert(!ReadsLeniently<std::string>);
  static_assert(!ReadsLeniently<std::vector<double>>);
  static_assert(!ReadsLeniently<std::vector<bool>>);
  static_assert(!ReadsLeniently<std::vector<std::string>>);
  static_assert(!ReadsLeniently<Json>);
  static_assert(!ReadsLeniently<Uuid>);
  static_assert(!ReadsLeniently<Timestamp>);
  REQUIRE(eros::core::detail::read_value<double>(Json(3)) == 3.0);
  REQUIRE_THROWS_AS(eros::core::detail::read_value<double>(Json(true)), Json::type_error);
}

TEST_CASE("support::a view into a Json argument is refused for a temporary") {
  using eros::core::Value;
  using eros::core::detail::Fields;
  static_assert(kFieldsTake<const Json&> && kFieldsTake<Json&>);
  static_assert(!kFieldsTake<Json> && !kFieldsTake<const Json>);
  static_assert(kStringValueTakes<const Json&> && kStringValueTakes<Json&>);
  static_assert(!kStringValueTakes<Json> && !kStringValueTakes<const Json>);
  static_assert(kUnitVariantNameTakes<const Json&> && kUnitVariantNameTakes<Json&>);
  static_assert(!kUnitVariantNameTakes<Json> && !kUnitVariantNameTakes<const Json>);
  static_assert(kFindFieldTakes<const Json&> && kFindFieldTakes<const Value&>);
  static_assert(!kFindFieldTakes<Json> && !kFindFieldTakes<Value>);

  // A named object still reads.
  const Json object = Json::parse(R"({"x":1})");
  Fields fields{object};
  REQUIRE(fields.required<std::int64_t>("x") == 1);
  REQUIRE(eros::core::detail::find_field(object, "x") == &object["x"]);
  const Json text("s");
  REQUIRE(eros::core::detail::string_value(text) == "s");
}

TEST_CASE("support::json_int rejects floats, strings and out-of-range values") {
  using eros::core::json_int;
  REQUIRE(json_int<std::uint8_t>(Json(7)) == 7);
  REQUIRE(json_int<std::uint8_t>(Json::parse("255")) == 255);
  REQUIRE_THROWS_AS(json_int<std::uint8_t>(Json(256)), Json::exception);
  REQUIRE_THROWS_AS(json_int<std::uint8_t>(Json(-1)), Json::exception);
  REQUIRE_THROWS_AS(json_int<std::uint8_t>(Json(1.5)), Json::exception);
  REQUIRE_THROWS_AS(json_int<std::uint8_t>(Json(7.0)), Json::exception);
  REQUIRE_THROWS_AS(json_int<std::uint8_t>(Json("7")), Json::exception);
  REQUIRE_THROWS_AS(json_int<std::uint8_t>(Json(nullptr)), Json::exception);
  REQUIRE_THROWS_AS(json_int<std::uint8_t>(Json(true)), Json::exception);
  REQUIRE(json_int<std::int64_t>(Json(-5)) == -5);
  REQUIRE(json_int<std::int64_t>(Json::parse("9223372036854775807")) ==
          std::numeric_limits<std::int64_t>::max());
  REQUIRE_THROWS_AS(json_int<std::int64_t>(Json::parse("9223372036854775808")), Json::exception);
  REQUIRE(json_int<std::uint64_t>(Json::parse("18446744073709551615")) ==
          std::numeric_limits<std::uint64_t>::max());
  REQUIRE_THROWS_AS(json_int<std::uint64_t>(Json(-1)), Json::exception);
  REQUIRE(json_int<std::int32_t>(Json::parse("-2147483648")) ==
          std::numeric_limits<std::int32_t>::min());
  REQUIRE_THROWS_AS(json_int<std::int32_t>(Json::parse("-2147483649")), Json::exception);
}

TEST_CASE("support::enum_from_json rejects an unknown wire string") {
  using eros::core::enum_from_json;
  using eros::core::enum_to_json;
  Letter got = Letter::A;
  enum_from_json(Json("beta"), got, kLetters);
  REQUIRE(got == Letter::B);
  enum_from_json(Json("alpha"), got, kLetters);
  REQUIRE(got == Letter::A);
  REQUIRE_THROWS_AS(enum_from_json(Json("gamma"), got, kLetters), Json::other_error);
  REQUIRE_THROWS_AS(enum_from_json(Json("Alpha"), got, kLetters), Json::other_error);
  REQUIRE_THROWS_AS(enum_from_json(Json(""), got, kLetters), Json::other_error);
  REQUIRE_THROWS_AS(enum_from_json(Json(1), got, kLetters), Json::type_error);
  REQUIRE_THROWS_AS(enum_from_json(Json(nullptr), got, kLetters), Json::type_error);
  REQUIRE(got == Letter::A);
  try {
    enum_from_json(Json("gamma"), got, kLetters);
    FAIL("enum_from_json accepted an unknown wire string");
  } catch (const Json::other_error& e) {
    REQUIRE(std::string{e.what()}.contains("gamma"));
  }

  Json j;
  enum_to_json(j, Letter::A, kLetters);
  REQUIRE(j.dump() == "\"alpha\"");
  enum_to_json(j, Letter::B, kLetters);
  REQUIRE(j.dump() == "\"beta\"");
}

TEST_CASE("support::enum_from_json takes serde's single-key unit-variant object") {
  using eros::core::enum_from_json;
  Letter got = Letter::A;
  enum_from_json(Json::parse(R"({"beta":null})"), got, kLetters);
  REQUIRE(got == Letter::B);
  enum_from_json(Json::parse(R"({"alpha":null})"), got, kLetters);
  REQUIRE(got == Letter::A);

  // Any other object is rejected: no key, two keys, an unknown key, or a key that carries data.
  got = Letter::B;
  for (const char* text : {
           "{}",
           R"({"alpha":null,"beta":null})",
           R"({"gamma":null})",
           R"({"Alpha":null})",
           R"({"":null})",
           R"({"alpha":{}})",
           R"({"alpha":1})",
           R"({"alpha":"alpha"})",
           R"({"alpha":[]})",
           R"({"alpha":false})",
       }) {
    REQUIRE_THROWS_AS(enum_from_json(Json::parse(text), got, kLetters), Json::exception);
  }
  // Neither is any other kind of value.
  for (const char* text : {"[\"alpha\"]", "[]", "true", "1.5"}) {
    REQUIRE_THROWS_AS(enum_from_json(Json::parse(text), got, kLetters), Json::type_error);
  }
  REQUIRE(got == Letter::B);
}

TEST_CASE("support::sorted_dump orders keys recursively and keeps number kinds") {
  using eros::core::sorted_dump;
  const Json input = Json::parse(R"({"b":1,"a":{"d":1.0,"c":[{"z":0,"y":1}]}})");
  // The input keeps its own key order; only the sorted copy is reordered.
  REQUIRE(input.dump() == R"({"b":1,"a":{"d":1.0,"c":[{"z":0,"y":1}]}})");
  REQUIRE(sorted_dump(input) == R"({"a":{"c":[{"y":1,"z":0}],"d":1.0},"b":1})");
  REQUIRE(sorted_dump(Json::parse("[3,2,1]")) == "[3,2,1]");
  REQUIRE(sorted_dump(Json::parse(R"({"b":-1,"a":18446744073709551615,"c":1})")) ==
          R"({"a":18446744073709551615,"b":-1,"c":1})");
  REQUIRE(sorted_dump(Json("text")) == "\"text\"");
  REQUIRE(sorted_dump(Json::object()) == "{}");
  // Keys order as bytes: upper case before lower case, shorter prefix first.
  REQUIRE(sorted_dump(Json::parse(R"({"b":0,"aa":0,"B":0,"a":0})")) ==
          R"({"B":0,"a":0,"aa":0,"b":0})");
}

TEST_CASE("support::a UUID and a timestamp have no sequence form") {
  // serde reads both through `deserialize_str`, so a byte array or a date array is a wrong type.
  for (const char* text : {
           "[1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16]",
           "[]",
           R"(["6f9619ff-8b86-d011-b42d-00c04fc964ff"])",
       }) {
    REQUIRE_THROWS_AS(Json::parse(text).get<Uuid>(), Json::exception);
  }
  for (const char* text : {R"(["2026-12-13T08:00:00Z"])", "[2026,12,13]", "[]"}) {
    REQUIRE_THROWS_AS(Json::parse(text).get<Timestamp>(), Json::exception);
  }
}

namespace {

// A struct with one field of each kind serde distinguishes when it reads a sequence:
//   a: String; b: Option<i64>; #[serde(default)] c: Option<i64>; #[serde(default = 7)] d: i64.
struct Sample {
  std::string a;
  std::optional<std::int64_t> b;
  std::optional<std::int64_t> c;
  std::int64_t d = 0;

  bool operator==(const Sample&) const = default;
};

Sample read_sample(const std::string& text) {
  using eros::core::detail::Fields;
  using eros::core::detail::read_struct;
  return read_struct(Json::parse(text), [](Fields& fields) {
    return Sample{
        .a = fields.required<std::string>("a"),
        .b = fields.option<std::int64_t>("b"),
        .c = fields.defaulted_option<std::int64_t>("c"),
        .d = fields.defaulted<std::int64_t>("d", 7),
    };
  });
}

} // namespace

TEST_CASE("support::read_struct reads an object by name and ignores the rest") {
  REQUIRE(read_sample(R"({"a":"x","b":1,"c":2,"d":3})") == Sample{"x", 1, 2, 3});
  // The order of the members does not matter, and unknown ones are skipped.
  REQUIRE(read_sample(R"({"d":3,"extra":[1],"c":2,"b":1,"a":"x"})") == Sample{"x", 1, 2, 3});
  // An `Option` field may be left out of an object, with or without `default`; `default` fills d.
  REQUIRE(read_sample(R"({"a":"x"})") == Sample{"x", std::nullopt, std::nullopt, 7});
  REQUIRE(read_sample(R"({"a":"x","b":null,"c":null})") ==
          Sample{"x", std::nullopt, std::nullopt, 7});
  REQUIRE_THROWS_AS(read_sample(R"({"b":1})"), Json::exception);
  REQUIRE_THROWS_AS(read_sample(R"({"a":"x","b":"1"})"), Json::exception);
  REQUIRE_THROWS_AS(read_sample(R"({"a":"x","d":null})"), Json::exception);
  REQUIRE_THROWS_AS(read_sample(R"({"a":"x","d":1.5})"), Json::exception);
}

TEST_CASE("support::read_struct reads an array by position, in the order the fields are asked") {
  REQUIRE(read_sample(R"(["x",1,2,3])") == Sample{"x", 1, 2, 3});
  // Only a tail of `default` fields may be left out.
  REQUIRE(read_sample(R"(["x",1,2])") == Sample{"x", 1, 2, 7});
  REQUIRE(read_sample(R"(["x",1])") == Sample{"x", 1, std::nullopt, 7});
  REQUIRE(read_sample(R"(["x",null])") == Sample{"x", std::nullopt, std::nullopt, 7});
  // A null for a `default` field that is not an `Option` is a null, not an absent element.
  REQUIRE_THROWS_AS(read_sample(R"(["x",null,null,null])"), Json::exception);
  // An `Option` without `default` is a position of its own: an array cannot leave it out.
  REQUIRE_THROWS_AS(read_sample(R"(["x"])"), Json::exception);
  REQUIRE_THROWS_AS(read_sample("[]"), Json::exception);
  // Nothing may follow the last field.
  REQUIRE_THROWS_AS(read_sample(R"(["x",1,2,3,4])"), Json::exception);
  REQUIRE_THROWS_AS(read_sample(R"(["x",1,2,3,null])"), Json::exception);
  // An element reads as its field's type, as a member would.
  REQUIRE_THROWS_AS(read_sample(R"([1,1])"), Json::exception);
  REQUIRE_THROWS_AS(read_sample(R"(["x","1"])"), Json::exception);
  REQUIRE_THROWS_AS(read_sample(R"(["x",1,2,null])"), Json::exception);
  REQUIRE_THROWS_AS(read_sample(R"(["x",1,2,[3]])"), Json::exception);
}

TEST_CASE("support::read_struct refuses anything but an object or an array") {
  for (const char* text : {"null", "true", "1", "1.5", R"("x")"}) {
    REQUIRE_THROWS_AS(read_sample(text), Json::type_error);
  }
}

TEST_CASE("support::Fields::next hands out the elements of an array one by one, a tag first") {
  using eros::core::detail::Fields;
  const Json array = Json::parse(R"(["tag",1])");
  Fields fields{array};
  const Json* tag = fields.next("type");
  REQUIRE(tag != nullptr);
  REQUIRE(tag->get<std::string>() == "tag");
  REQUIRE(fields.defaulted<std::int64_t>("n", 0) == 1);
  fields.end();
  // Past the end there is nothing, however often it is asked.
  REQUIRE(fields.next("more") == nullptr);
  REQUIRE(fields.next("more") == nullptr);

  const Json object = Json::parse(R"({"type":"tag","n":1})");
  Fields named{object};
  REQUIRE(named.next("n") != nullptr);
  REQUIRE(named.next("type") != nullptr);
  REQUIRE(named.next("absent") == nullptr);
  named.end();
}

namespace {

void from_json(const Json& j, Letter& value) { eros::core::enum_from_json(j, value, kLetters); }

// An enum, an optional enum and a string: what a `UserAction` variant holds, in small.
struct Pick {
  Letter letter = Letter::A;
  std::optional<Letter> maybe;
  std::string text;

  bool operator==(const Pick&) const = default;
};

Pick read_pick(const std::string& text, eros::core::detail::Reading reading) {
  using eros::core::detail::Fields;
  return eros::core::detail::read_struct(
      Json::parse(text),
      [](Fields& fields) {
        return Pick{
            .letter = fields.required<Letter>("letter"),
            .maybe = fields.defaulted_option<Letter>("maybe"),
            .text = fields.defaulted<std::string>("text", ""),
        };
      },
      reading);
}

} // namespace

TEST_CASE("support::buffered fields read a unit variant as null or an empty map") {
  using eros::core::detail::Reading;
  const Pick beta{.letter = Letter::B, .maybe = std::nullopt, .text = ""};
  const Pick both{.letter = Letter::B, .maybe = Letter::A, .text = ""};
  for (const char* text : {
           R"({"letter":"beta"})",
           R"({"letter":{"beta":null}})",
           R"({"letter":{"beta":{}}})",
           R"(["beta"])",
           R"([{"beta":null}])",
           R"([{"beta":{}}])",
       }) {
    REQUIRE(read_pick(text, Reading::Buffered) == beta);
  }
  REQUIRE(read_pick(R"({"letter":{"beta":{}},"maybe":{"alpha":{}}})", Reading::Buffered) == both);
  REQUIRE(read_pick(R"([{"beta":{}},{"alpha":{}}])", Reading::Buffered) == both);
  REQUIRE(read_pick(R"([{"beta":{}},null])", Reading::Buffered) == beta);
  // The allowance is an empty map under one variant name, and only for an enum.
  for (const char* text : {
           R"({"letter":{"beta":{"x":1}}})",
           R"({"letter":{"beta":{"x":{}}}})",
           R"({"letter":{"beta":[]}})",
           R"({"letter":{"beta":{},"alpha":{}}})",
           R"({"letter":{"gamma":{}}})",
           R"({"letter":{"":{}}})",
           R"({"letter":{}})",
           R"({"letter":[{"beta":{}}]})",
           R"({"letter":"beta","maybe":{"alpha":[]}})",
           R"({"letter":"beta","text":{}})",
           R"({"letter":"beta","text":{"alpha":{}}})",
           R"([{"beta":{}},null,{}])",
       }) {
    REQUIRE_THROWS_AS(read_pick(text, Reading::Buffered), Json::exception);
  }
}

TEST_CASE("support::direct fields read a unit variant from null alone") {
  using eros::core::detail::Reading;
  REQUIRE(read_pick(R"({"letter":{"beta":null}})", Reading::Direct) ==
          Pick{.letter = Letter::B, .maybe = std::nullopt, .text = ""});
  for (const char* text : {
           R"({"letter":{"beta":{}}})",
           R"({"letter":"beta","maybe":{"alpha":{}}})",
           R"([{"beta":{}}])",
           R"([{"beta":null},{"alpha":{}}])",
       }) {
    REQUIRE_THROWS_AS(read_pick(text, Reading::Direct), Json::exception);
  }
}
