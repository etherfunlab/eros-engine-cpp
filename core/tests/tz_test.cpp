// SPDX-License-Identifier: MIT
// The goldens `tools/tz-golden` writes from chrono-tz 0.10.4 and chrono 0.4.45, read back. A
// sample and a digest are formed as the generator forms them (`tools/tz-golden/src/golden.rs`).

#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "tz_internal.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace eros::core::tz {

namespace {

using Line = nlohmann::json;

std::vector<Line> golden(std::string_view name) {
  const auto path = std::filesystem::path{EROS_REPO_ROOT} / "core" / "tests" / "goldens" / "tz" /
                    (std::string{name} + ".jsonl");
  std::ifstream in(path);
  REQUIRE(in.good());
  std::vector<Line> lines;
  std::string text;
  while (std::getline(in, text)) {
    lines.push_back(Line::parse(text));
  }
  return lines;
}

Timestamp instant(std::int64_t secs) {
  const std::optional<Timestamp> value = Timestamp::from_timestamp(secs);
  if (!value) {
    throw std::logic_error("test instant out of range");
  }
  return *value;
}

std::string sample(const Zone& zone, std::int64_t secs) {
  const Timestamp utc = instant(secs);
  const LocalTime local = zone.at(utc);
  std::string date = "null";
  try {
    date = std::format("\"{}\"", zone.local_date(utc).to_string());
  } catch (const std::logic_error& e) {
    CHECK(std::string_view{e.what()} == "Local time out of range for `NaiveDateTime`");
  }
  return std::format("[{},{},{},{},{},{},{},{},{},\"{}\",{}]", secs, local.year, local.month,
                     local.day, local.hour, local.minute, local.second, local.weekday,
                     local.offset_seconds, local.abbreviation, date);
}

struct Fnv1a {
  std::uint64_t state = 0xCBF29CE484222325U;
  void feed(std::string_view bytes) {
    for (const char c : bytes) {
      state ^= static_cast<unsigned char>(c);
      state *= 0x00000100000001B3U;
    }
  }
  void feed_sample(const Zone& zone, std::int64_t secs) {
    feed(sample(zone, secs));
    feed("\n");
  }
  [[nodiscard]] std::string hex() const { return std::format("{:016x}", state); }
};

// The local time that lies `secs` after 1970-01-01T00:00:00.
LocalDateTime local_time(std::int64_t secs) {
  constexpr std::int64_t kDay = 86'400;
  const std::int64_t of_day = ((secs % kDay) + kDay) % kDay;
  const auto date = NaiveDate::from_epoch_days(static_cast<std::int32_t>((secs - of_day) / kDay));
  if (!date) {
    throw std::logic_error("test date out of range");
  }
  return {
      .date = *date,
      .hour = static_cast<std::uint32_t>(of_day / 3600),
      .minute = static_cast<std::uint32_t>((of_day / 60) % 60),
      .second = static_cast<std::uint32_t>(of_day % 60),
  };
}

std::string local_sample(const Zone& zone, std::int64_t secs) {
  const auto text = [](std::optional<Timestamp> value) {
    return value ? std::to_string(value->timestamp()) : std::string{"null"};
  };
  const LocalResult result = local_to_utc(zone, local_time(secs));
  return std::format("[{},{},{}]", secs, text(result.earliest), text(result.latest));
}

Zone zone_named(std::string_view name) {
  const auto zone = Zone::from_name(name);
  if (!zone) {
    throw std::logic_error("test zone does not parse");
  }
  return *zone;
}

Timestamp utc(std::int32_t year, std::uint32_t month, std::uint32_t day, std::uint32_t hour,
              std::uint32_t minute, std::uint32_t second) {
  const auto value = Timestamp::with_ymd_and_hms(year, month, day, hour, minute, second);
  if (!value) {
    throw std::logic_error("No such local time");
  }
  return *value;
}

} // namespace

TEST_CASE("tz::every golden instant matches") {
  const std::vector<Line> zones = golden("zones");
  REQUIRE(zones.size() > 1);
  const auto instants = zones.front().at("instants").get<std::vector<std::int64_t>>();
  CHECK(zones.size() - 1 == zone_count());
  for (std::size_t i = 1; i < zones.size(); ++i) {
    const Line& line = zones[i];
    const auto name = line.at("zone").get<std::string>();
    INFO(name);
    const Zone zone = zone_named(name);
    CHECK(zone.name() == name);

    const std::span<const std::int64_t> at = transitions(name);
    CHECK(at.size() == line.at("transitions").get<std::size_t>());
    Fnv1a around;
    for (const std::int64_t t : at) {
      for (const std::int64_t secs : {t - 1, t, t + 1}) {
        around.feed_sample(zone, secs);
      }
    }
    CHECK(around.hex() == line.at("transitions_digest").get<std::string>());

    Fnv1a locals;
    for (const std::int64_t t : at) {
      const std::int64_t before = t + zone.at(instant(t - 1)).offset_seconds;
      const std::int64_t after = t + zone.at(instant(t)).offset_seconds;
      const std::int64_t first = std::min(before, after);
      const std::int64_t end = std::max(before, after);
      for (const std::int64_t secs :
           {first - 1, first, first + ((end - first) / 2), end - 1, end}) {
        locals.feed(local_sample(zone, secs));
        locals.feed("\n");
      }
    }
    CHECK(locals.hex() == line.at("locals_digest").get<std::string>());

    Fnv1a fixed;
    for (const std::int64_t secs : instants) {
      fixed.feed_sample(zone, secs);
    }
    CHECK(fixed.hex() == line.at("instants_digest").get<std::string>());
  }

  for (const Line& line : golden("samples")) {
    const auto name = line.at("zone").get<std::string>();
    const Line& expected = line.at("sample");
    INFO(name << " at " << expected.at(0).get<std::int64_t>());
    CHECK(sample(zone_named(name), expected.at(0).get<std::int64_t>()) == expected.dump());
  }
}

TEST_CASE("tz::refuses unknown name as chrono-tz") {
  const auto mars = Zone::from_name("Mars/Olympus");
  REQUIRE_FALSE(mars);
  CHECK(mars.error() == "failed to parse timezone");

  for (const Line& line : golden("names")) {
    const auto name = line.at("name").get<std::string>();
    INFO(name);
    const auto zone = Zone::from_name(name);
    if (line.contains("parsed")) {
      REQUIRE(zone);
      CHECK(zone->name() == line.at("parsed").get<std::string>());
    } else {
      REQUIRE_FALSE(zone);
      CHECK(zone.error() == line.at("error").get<std::string>());
    }
  }
}

TEST_CASE("tz::america chicago dst edges") {
  const Zone chicago = zone_named("America/Chicago");
  const Timestamp before = utc(2026, 3, 8, 7, 59, 59);
  const Timestamp after = utc(2026, 3, 8, 8, 0, 0);
  CHECK(chicago.at(before) == LocalTime{.year = 2026,
                                        .month = 3,
                                        .day = 8,
                                        .hour = 1,
                                        .minute = 59,
                                        .second = 59,
                                        .weekday = 6,
                                        .offset_seconds = -21'600,
                                        .abbreviation = "CST"});
  CHECK(chicago.at(after) == LocalTime{.year = 2026,
                                       .month = 3,
                                       .day = 8,
                                       .hour = 3,
                                       .minute = 0,
                                       .second = 0,
                                       .weekday = 6,
                                       .offset_seconds = -18'000,
                                       .abbreviation = "CDT"});
  CHECK(chicago.local_date(after).to_string() == "2026-03-08");
  // Back to CST on 2026-11-01 at 07:00Z: 01:59:59 CDT, then 01:00:00 CST.
  CHECK(chicago.at(utc(2026, 11, 1, 6, 59, 59)).abbreviation == "CDT");
  CHECK(chicago.at(utc(2026, 11, 1, 7, 0, 0)).hour == 1);
  CHECK(chicago.at(utc(2026, 11, 1, 7, 0, 0)).abbreviation == "CST");
}

TEST_CASE("tz::a local time names none, one or two instants") {
  const Zone chicago = zone_named("America/Chicago");
  // 02:00 to 03:00 on 8 March does not come, 01:00 to 02:00 on 1 November comes twice.
  CHECK(local_sample(chicago, 1'772'935'199) == "[1772935199,1772956799,1772956799]");
  CHECK(local_sample(chicago, 1'772'937'000) == "[1772937000,null,null]");
  CHECK(local_sample(chicago, 1'793'496'600) == "[1793496600,1793514600,1793518200]");

  const Timestamp once = utc(2026, 3, 8, 7, 59, 59);
  const Timestamp again = utc(2026, 11, 1, 7, 30, 0);
  CHECK(LocalResult{.earliest = once, .latest = once}.single() == once);
  CHECK_FALSE(LocalResult{.earliest = once, .latest = again}.single());
  CHECK_FALSE(LocalResult{}.single());
}

TEST_CASE("tz::asia singapore fallback offset") {
  // Asia/Singapore is upstream's zone when none is set.
  const Zone singapore = zone_named("Asia/Singapore");
  const LocalTime local = singapore.at(utc(2026, 12, 15, 12, 0, 0));
  CHECK(local.offset_seconds == 8 * 3'600);
  CHECK(local.abbreviation == "+08");
  CHECK(local.hour == 20);
  CHECK(singapore.local_date(utc(2026, 12, 15, 16, 0, 0)).to_string() == "2026-12-16");
  // +07:30 until 1981-12-31T16:00:00Z.
  CHECK(singapore.at(utc(1981, 12, 31, 15, 59, 59)).offset_seconds == 27'000);
  CHECK(singapore.at(utc(1981, 12, 31, 16, 0, 0)).offset_seconds == 28'800);
}

TEST_CASE("tz::a local date beyond chrono's range throws chrono's panic") {
  const Zone kiritimati = zone_named("Pacific/Kiritimati");
  const Timestamp last = utc(262'142, 12, 31, 23, 59, 59);
  CHECK(kiritimati.at(last).year == 262'143);
  CHECK_THROWS_AS(kiritimati.local_date(last), std::logic_error);
  CHECK(zone_named("UTC").local_date(last).to_string() == "+262142-12-31");
}

} // namespace eros::core::tz
