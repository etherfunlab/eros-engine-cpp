// SPDX-License-Identifier: MIT
// Upstream's `holiday.rs`: its own tests, and the goldens `tools/holiday-golden` writes from the
// crates it asks (`tools/holiday-golden/src/golden.rs` describes them).

#include "log.hpp"
#include "prompt/holiday.hpp"
#include "prompt/holiday_internal.hpp"
#include "prompt/prompt.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace holiday = eros::server::holiday;
using eros::core::NaiveDate;
using eros::core::Timestamp;
using holiday::bounded_raw;
using holiday::CountryCode;
using holiday::holidays_on;
using holiday::SubDivision;
using holiday::UserLocale;

namespace {

using Names = std::vector<std::string>;
using Line = nlohmann::json;

std::vector<Line> golden(std::string_view name) {
  const auto path = std::filesystem::path{EROS_REPO_ROOT} / "server" / "tests" / "goldens" /
                    "holiday" / (std::string{name} + ".jsonl");
  std::ifstream in(path);
  REQUIRE(in.good());
  std::vector<Line> lines;
  std::string text;
  while (std::getline(in, text)) {
    lines.push_back(Line::parse(text));
  }
  if (lines.empty()) {
    throw std::logic_error("an empty golden");
  }
  return lines;
}

// A golden's string, or null.
std::optional<std::string> text_of(const Line& value) {
  return value.is_null() ? std::nullopt : std::optional{value.get<std::string>()};
}

NaiveDate d(std::int32_t year, std::uint32_t month, std::uint32_t day) {
  const auto date = NaiveDate::from_ymd_opt(year, month, day);
  if (!date) {
    throw std::logic_error("invalid test date");
  }
  return *date;
}

NaiveDate parse_date(const std::string& text) {
  return d(std::stoi(text.substr(0, 4)), static_cast<std::uint32_t>(std::stoi(text.substr(5, 2))),
           static_cast<std::uint32_t>(std::stoi(text.substr(8, 2))));
}

Timestamp utc(std::int32_t year, std::uint32_t month, std::uint32_t day, std::uint32_t hour) {
  const auto value = Timestamp::with_ymd_and_hms(year, month, day, hour, 0, 0);
  if (!value) {
    throw std::logic_error("invalid test instant");
  }
  return *value;
}

// The value of an optional the test needs.
template <class T> T some(const std::optional<T>& value) {
  if (!value) {
    throw std::logic_error("the test needs a value");
  }
  return *value;
}

std::optional<CountryCode> cc(std::string_view code) { return CountryCode::parse(code); }

struct Fnv1a {
  std::uint64_t state = 0xCBF29CE484222325U;
  void feed(std::string_view bytes) {
    for (const char c : bytes) {
      state ^= static_cast<unsigned char>(c);
      state *= 0x00000100000001B3U;
    }
  }
  [[nodiscard]] std::string hex() const { return std::format("{:016x}", state); }
};

// A country, a day, and the label its calendar has there.
using Labelled = std::tuple<std::string_view, NaiveDate, std::string_view>;

void check_none(const std::vector<Labelled>& cases) {
  for (const auto& [country, date, label] : cases) {
    INFO(country << " " << date.to_string() << ": " << label);
    CHECK(holidays_on(date, cc(country), std::nullopt).empty());
  }
}

} // namespace

TEST_CASE("holiday::record_raw_copies_present_values_and_skips_blank_or_overlong_ones") {
  eros::core::Value metadata = eros::core::Value::object();
  holiday::record_raw(metadata, "Asia/Taipei", "", std::string(65, 'x'));
  CHECK(metadata == eros::core::Value{{"user_timezone", "Asia/Taipei"}});

  eros::core::Value kept = {{"tier", "x"}};
  holiday::record_raw(kept, std::nullopt, " TW ", "TPE");
  CHECK(kept == eros::core::Value{{"tier", "x"}, {"user_country", "TW"}, {"user_region", "TPE"}});

  eros::core::Value empty = eros::core::Value::object();
  holiday::record_raw(empty, std::nullopt, std::nullopt, std::nullopt);
  CHECK(empty.empty());
}

TEST_CASE("holiday::bounded_raw_applies_the_same_rule_as_record_raw") {
  CHECK(bounded_raw(std::nullopt) == std::nullopt);
  CHECK(bounded_raw(std::string{}) == std::nullopt);
  // Blank.
  CHECK(bounded_raw(std::string{"   "}) == std::nullopt);
  // Overlong (65).
  CHECK(bounded_raw(std::string(65, 'x')) == std::nullopt);
  // 64 characters kept.
  CHECK(bounded_raw(std::string(64, 'x')) == std::string(64, 'x'));
  // Trimmed.
  CHECK(bounded_raw(std::string{"  Asia/Taipei  "}) == "Asia/Taipei");
}

TEST_CASE("holiday::mid_autumn_2026_reaches_every_country_and_none") {
  CHECK(holidays_on(d(2026, 9, 25), std::nullopt, std::nullopt) == Names{"中秋节"});
  CHECK(holidays_on(d(2026, 9, 25), cc("US"), std::nullopt) == Names{"中秋节"});
  CHECK(holidays_on(d(2026, 9, 25), cc("CN"), std::nullopt) ==
        Names{"中秋节", "Mid-Autumn Festival"});
}

TEST_CASE("holiday::lunar_festivals_come_from_tyme4rs") {
  CHECK(holidays_on(d(2026, 8, 19), std::nullopt, std::nullopt) == Names{"七夕节"});
  CHECK(holidays_on(d(2027, 2, 5), std::nullopt, std::nullopt) == Names{"除夕"});
  CHECK(holidays_on(d(2027, 2, 6), std::nullopt, std::nullopt) == Names{"春节"});
}

TEST_CASE("holiday::regions") {
  SECTION("subdivision_map_carries_national_holidays") {
    CHECK(holidays_on(d(2026, 11, 26), cc("US"), SubDivision::parse("CA")) ==
          Names{"Thanksgiving Day"});
  }
  SECTION("a_region_the_country_lacks_falls_back_to_national") {
    CHECK(SubDivision::parse("ENG"));
    CHECK(holidays_on(d(2026, 11, 26), cc("US"), SubDivision::parse("ENG")) ==
          Names{"Thanksgiving Day"});
  }
  SECTION("digit_leading_regions_parse_through_the_underscore_prefix") {
    const SubDivision region = some(SubDivision::parse("1"));
    CHECK(region.name() == "_1");
    CHECK(region == SubDivision::parse("_1"));
  }
}

TEST_CASE("holiday::in_lieu_days_are_dropped") {
  check_none({
      {"US", d(2026, 7, 3), "Independence Day (observed)"},
      {"CN", d(2026, 1, 2), "Day off (substituted from 01/04/2026)"},
      {"JP", d(2026, 5, 6), "Substitute Holiday"},
      {"KR", d(2026, 3, 2), "Alternative holiday for Independence Movement Day"},
      {"TH", d(2026, 6, 1), "Visakha Bucha (in lieu)"},
      {"TH", d(2026, 12, 7), "three `(in lieu)` parts joined with `; `"},
      {"TH", d(2000, 1, 3), "Special In Lieu Holiday"},
      {"TH", d(2026, 1, 2), "Bridge Public Holiday"},
      {"AR", d(2025, 11, 21), "Bridge Public Holiday"},
      {"AO", d(2026, 1, 2), "Day off for New Year's Day"},
      {"UZ", d(2024, 12, 31), "Additional day off by Presidential decree"},
      {"KH", d(2020, 8, 18), "Khmer New Year's Replacement Holiday"},
  });
}

TEST_CASE("holiday::in_lieu_days_whose_label_does_not_say_so_are_dropped_per_country") {
  check_none({
      {"JP", d(2026, 9, 22), "National Holiday"},
      {"CL", d(2024, 9, 20), "National Holiday"},
      {"KR", d(2025, 1, 27), "Temporary Public Holiday"},
      {"MH", d(2022, 12, 26), "Christmas Day Holiday"},
      {"MH", d(2023, 1, 2), "New Year's Day Holiday"},
      {"MH", d(2024, 11, 18), "President's Day Holiday"},
  });
}

TEST_CASE("holiday::a_joined_entry_keeps_the_real_holiday_and_drops_the_in_lieu_part") {
  // AU-NT 2033-12-26: "Boxing Day; Christmas Day (observed)".
  CHECK(holidays_on(d(2033, 12, 26), cc("AU"), SubDivision::parse("NT")) == Names{"Boxing Day"});
}

TEST_CASE("holiday::fixed_observances_reach_every_country") {
  const auto has = [](NaiveDate date, std::optional<CountryCode> country, std::string_view name) {
    return std::ranges::contains(holidays_on(date, country, std::nullopt), name);
  };
  for (const auto& country : {std::optional<CountryCode>{}, cc("US"), cc("CN"), cc("TW")}) {
    CHECK(has(d(2027, 2, 14), country, "情人节"));
    CHECK(has(d(2026, 12, 24), country, "平安夜"));
  }
}

TEST_CASE("holiday::political_days_are_dropped") {
  check_none({
      {"CN", d(2026, 10, 1), "National Day"},
      {"TW", d(2026, 10, 10), "National Day"},
      {"US", d(2026, 7, 4), "Independence Day"},
      {"IN", d(2027, 1, 26), "Republic Day"},
      {"KR", d(2026, 10, 3), "National Foundation Day"},
      {"JP", d(2026, 2, 11), "Foundation Day"},
      {"DE", d(2026, 10, 3), "German Unity Day"},
      {"KR", d(2026, 3, 1), "Independence Movement Day"},
      {"KR", d(2026, 8, 15), "Liberation Day"},
      {"TW", d(2026, 2, 28), "Peace Memorial Day"},
      {"TW", d(2026, 10, 25), "Taiwan Restoration and Guningtou Victory Memorial Day"},
      {"CN", d(2015, 9, 3), "70th Anniversary of the Victory of …"},
      {"HK", d(2026, 7, 1), "Hong Kong S.A.R. Establishment Day"},
      {"RU", d(2026, 5, 9), "Victory Day"},
      {"US", d(2026, 5, 25), "Memorial Day"},
  });
  for (const auto& country : {std::optional<CountryCode>{}, cc("CN"), cc("TW"), cc("US")}) {
    CHECK(holidays_on(d(2026, 10, 9), country, std::nullopt).empty());
    CHECK(holidays_on(d(2026, 10, 10), country, std::nullopt).empty());
    CHECK(holidays_on(d(2026, 10, 25), country, std::nullopt).empty());
  }
}

TEST_CASE("holiday::new_year_and_christmas_fill_in_only_where_the_calendar_has_none") {
  // TW's 01-01 (Founding Day of the Republic of China) and 12-25 (Constitution Day) are dropped;
  // CN has no Christmas.
  CHECK(holidays_on(d(2027, 1, 1), cc("TW"), std::nullopt) == Names{"新年快乐"});
  CHECK(holidays_on(d(2027, 1, 1), std::nullopt, std::nullopt) == Names{"新年快乐"});
  CHECK(holidays_on(d(2027, 1, 1), cc("CN"), std::nullopt) == Names{"New Year's Day"});
  for (const auto& country : {std::optional<CountryCode>{}, cc("TW"), cc("CN")}) {
    CHECK(holidays_on(d(2026, 12, 25), country, std::nullopt) == Names{"Season's Greetings"});
  }
  CHECK(holidays_on(d(2026, 12, 25), cc("US"), std::nullopt) == Names{"Christmas Day"});
}

TEST_CASE("holiday::a_day_outside_the_table_has_only_the_fixed_days") {
  CHECK(holidays_on(d(1950, 1, 1), cc("US"), std::nullopt) == Names{"新年快乐"});
  CHECK(holidays_on(d(2200, 12, 25), cc("US"), std::nullopt) == Names{"Season's Greetings"});
  CHECK(holidays_on(d(2200, 7, 14), cc("FR"), std::nullopt).empty());
}

TEST_CASE("holiday::resolve") {
  SECTION("country_falls_back_to_the_timezone_only_when_absent") {
    CHECK(UserLocale::resolve("Asia/Taipei", std::nullopt, std::nullopt).country == cc("TW"));
    CHECK(UserLocale::resolve("Asia/Taipei", "XX", std::nullopt).country == std::nullopt);
    CHECK(UserLocale::resolve("Asia/Calcutta", std::nullopt, std::nullopt).country == std::nullopt);
  }
  SECTION("a_region_counts_only_beside_a_named_country") {
    CHECK(UserLocale::resolve("America/Los_Angeles", std::nullopt, "CA").region == std::nullopt);
    CHECK(UserLocale::resolve(std::nullopt, "US", "CA").region == SubDivision::parse("CA"));
    CHECK(UserLocale::resolve(std::nullopt, "US", "ZZZ").region == std::nullopt);
  }
  SECTION("blank_strings_are_absent") {
    CHECK(UserLocale::resolve("", " ", "") == UserLocale{});
    // A blank country is absent, so the time zone still supplies one.
    CHECK(UserLocale::resolve("Asia/Taipei", "", std::nullopt).country == cc("TW"));
  }
  SECTION("an_unparseable_timezone_is_absent_and_yields_no_holidays") {
    const UserLocale locale = UserLocale::resolve("Not/AZone", "CN", std::nullopt);
    CHECK(locale.timezone == std::nullopt);
    CHECK(locale.country == cc("CN"));
    CHECK(holiday::upcoming(locale, utc(2026, 9, 25, 4)).empty());
  }
}

TEST_CASE("holiday::an_unparseable_timezone_is_warned_of_with_64_characters_of_it") {
  // The log keeps a pointer to its stream until the next `init`.
  static std::ostringstream lines;
  static std::ostringstream after;
  const auto no_variables = [](std::string_view) { return std::optional<std::string>{}; };
  eros::server::log::init(no_variables, lines, std::cerr);
  std::string given = " \"";
  std::string shown = "\\\"";
  for (int i = 0; i < 70; ++i) {
    given += "é";
    shown += i < 63 ? "é" : "";
  }
  UserLocale::resolve(given, std::nullopt, std::nullopt);
  UserLocale::resolve("  ", std::nullopt, std::nullopt);
  eros::server::log::init(no_variables, after, std::cerr);
  const std::string logged = lines.str();
  CHECK(std::ranges::count(logged, '\n') == 1);
  CHECK(logged.ends_with(std::format("  WARN eros_engine_cpp::holiday: unparseable user_timezone; "
                                     "treated as absent user_timezone=\"{}\"\n",
                                     shown)));
}

TEST_CASE("holiday::upcoming_counts_days_in_the_users_zone_across_a_month_boundary") {
  // 2026-04-30 04:00 UTC = 12:00 in Shanghai. CN Labor Day 05-01..02; 05-04 "(observed)" drops out.
  const UserLocale locale = UserLocale::resolve("Asia/Shanghai", std::nullopt, std::nullopt);
  std::vector<int> days;
  for (const auto& [ahead, names] : holiday::upcoming(locale, utc(2026, 4, 30, 4))) {
    days.push_back(ahead);
  }
  CHECK(days == std::vector{1, 2});
}

TEST_CASE("holiday::the_users_date_not_utc_decides_today") {
  // 2026-09-24 20:00 UTC is already 09-25 (中秋) in Taipei, still 09-24 in LA.
  const Timestamp now = utc(2026, 9, 24, 20);
  const auto taipei =
      holiday::upcoming(UserLocale::resolve("Asia/Taipei", "TW", std::nullopt), now);
  REQUIRE_FALSE(taipei.empty());
  CHECK(taipei.front() == std::pair{std::uint8_t{0}, Names{"中秋节", "Mid-Autumn Festival"}});
  const auto la =
      holiday::upcoming(UserLocale::resolve("America/Los_Angeles", "US", std::nullopt), now);
  REQUIRE_FALSE(la.empty());
  CHECK(la.front() == std::pair{std::uint8_t{1}, Names{"中秋节"}});
}

TEST_CASE("prompt::holidays_follow_the_users_date_not_the_persona_clock") {
  const Timestamp now = utc(2026, 9, 24, 20);
  const UserLocale la = UserLocale::resolve("America/Los_Angeles", "US", std::nullopt);
  const auto context = eros::server::prompt::NowContext::for_user(la, now);
  CHECK(context.now == now);
  CHECK(some(context.user_timezone).name() == "America/Los_Angeles");
  REQUIRE_FALSE(context.holidays.empty());
  CHECK(context.holidays.front() == std::pair{std::uint8_t{1}, Names{"中秋节"}});
}

TEST_CASE("holiday::golden public holidays") {
  std::size_t days = 0;
  for (const Line& line : golden("public")) {
    INFO(line.dump());
    const CountryCode country = some(cc(line.at("country").get<std::string>()));
    const SubDivision region = some(SubDivision::parse(line.at("region").get<std::string>()));
    const std::vector<NaiveDate> dates = holiday::public_days(country, region);
    CHECK(dates.size() == line.at("days").get<std::size_t>());
    days += dates.size();
    Fnv1a digest;
    for (const NaiveDate date : dates) {
      digest.feed(date.to_string());
      for (const std::string& name : holidays_on(date, country, region)) {
        digest.feed("\t");
        digest.feed(name);
      }
      digest.feed("\n");
    }
    CHECK(digest.hex() == line.at("digest").get<std::string>());
  }
  CHECK(days > 300'000);
}

TEST_CASE("holiday::golden festivals") {
  for (const Line& line : golden("festivals")) {
    const auto year = line.at("year").get<std::int32_t>();
    Line days = Line::array();
    std::optional<NaiveDate> date = d(year, 1, 1);
    for (; date && date->year() == year; date = date->checked_add_days(1)) {
      const Names names = holidays_on(*date, std::nullopt, std::nullopt);
      if (!names.empty()) {
        days.push_back(Line::array({date->to_string(), names}));
      }
    }
    CHECK(days == line.at("days"));
  }
}

TEST_CASE("holiday::golden days") {
  for (const Line& line : golden("days")) {
    INFO(line.dump());
    const auto country = text_of(line.at("country"));
    const auto region = text_of(line.at("region"));
    CHECK(holidays_on(parse_date(line.at("date").get<std::string>()),
                      country ? cc(*country) : std::nullopt,
                      region ? SubDivision::parse(*region) : std::nullopt) ==
          line.at("names").get<Names>());
  }
}

TEST_CASE("holiday::golden locales") {
  const auto name = [](const auto& value) {
    return value ? std::optional{std::string{value->name()}} : std::nullopt;
  };
  for (const Line& line : golden("zones")) {
    INFO(line.dump());
    const UserLocale locale =
        UserLocale::resolve(line.at("zone").get<std::string>(), std::nullopt, std::nullopt);
    CHECK(name(locale.timezone) == line.at("zone").get<std::string>());
    CHECK(name(locale.country) == text_of(line.at("country")));
  }
  for (const Line& line : golden("resolve")) {
    INFO(line.dump());
    const Line& given = line.at("given");
    const UserLocale locale =
        UserLocale::resolve(text_of(given.at(0)), text_of(given.at(1)), text_of(given.at(2)));
    CHECK(name(locale.timezone) == text_of(line.at("timezone")));
    CHECK(name(locale.country) == text_of(line.at("country")));
    CHECK(name(locale.region) == text_of(line.at("region")));
  }
  const std::vector<Line> codes = golden("codes");
  REQUIRE(codes.size() == 2);
  const auto countries = holiday::country_names();
  CHECK(Names(countries.begin(), countries.end()) == codes[0].at("countries").get<Names>());
  for (const std::string_view code : countries) {
    CHECK(name(cc(code)) == std::string{code});
  }
  const auto regions = holiday::region_names();
  CHECK(Names(regions.begin(), regions.end()) == codes[1].at("regions").get<Names>());
  for (const std::string_view code : regions) {
    CHECK(name(SubDivision::parse(code)) == std::string{code});
  }
}

TEST_CASE("holiday::golden upcoming") {
  for (const Line& line : golden("upcoming")) {
    INFO(line.dump());
    const Line& given = line.at("given");
    const Timestamp now = some(Timestamp::from_timestamp(line.at("now").get<std::int64_t>()));
    const UserLocale locale =
        UserLocale::resolve(text_of(given.at(0)), text_of(given.at(1)), text_of(given.at(2)));
    Line days = Line::array();
    for (const auto& [ahead, names] : holiday::upcoming(locale, now)) {
      days.push_back(Line::array({ahead, names}));
    }
    CHECK(days == line.at("upcoming"));
  }
}
