// SPDX-License-Identifier: MIT
#include "eros/core/json.hpp"
#include "eros/core/numeric.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"

#include <catch2/catch_test_macros.hpp>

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

Timestamp base_time() {
  using namespace std::chrono;
  return sys_days{2026y / 12 / 13} + 6h + 35min + 31s;
}

} // namespace

TEST_CASE("support::rfc3339 output follows chrono AutoSi with Z") {
  using namespace std::chrono;
  using eros::core::format_rfc3339;
  const Timestamp base = base_time();
  REQUIRE(format_rfc3339(base) == "2026-12-13T06:35:31Z");
  REQUIRE(format_rfc3339(base + 120ms) == "2026-12-13T06:35:31.120Z");
  REQUIRE(format_rfc3339(base + 123456us) == "2026-12-13T06:35:31.123456Z");
  REQUIRE(format_rfc3339(base + 123456789ns) == "2026-12-13T06:35:31.123456789Z");
  REQUIRE(format_rfc3339(base + 100ns) == "2026-12-13T06:35:31.000000100Z");
}

TEST_CASE("support::rfc3339 output before the epoch and at the clock's ends") {
  using namespace std::chrono;
  using eros::core::format_rfc3339;
  const Timestamp epoch{};
  REQUIRE(format_rfc3339(epoch) == "1970-01-01T00:00:00Z");
  REQUIRE(format_rfc3339(epoch - 1ns) == "1969-12-31T23:59:59.999999999Z");
  REQUIRE(format_rfc3339(epoch - 1500ms) == "1969-12-31T23:59:58.500Z");
  REQUIRE(format_rfc3339(Timestamp::max()) == "2262-04-11T23:47:16.854775807Z");
  REQUIRE(format_rfc3339(Timestamp::min()) == "1677-09-21T00:12:43.145224192Z");
}

TEST_CASE("support::rfc3339 input converts offsets to UTC") {
  using namespace std::chrono;
  using eros::core::parse_rfc3339;
  const Timestamp base = base_time();
  REQUIRE(parse_rfc3339("2026-12-13T06:35:31Z") == base);
  REQUIRE(parse_rfc3339("2026-12-13T14:35:31+08:00") == base);
  REQUIRE(parse_rfc3339("2026-12-13T01:05:31-05:30") == base);
  REQUIRE(parse_rfc3339("2026-12-13T06:35:31.5Z") == base + 500ms);
  REQUIRE(parse_rfc3339("2026-12-13T06:35:31.123456789Z") == base + 123456789ns);
  // chrono's offset scanner takes a lower-case zulu designator.
  REQUIRE(parse_rfc3339("2026-12-13T06:35:31z") == base);
  REQUIRE(parse_rfc3339("2026-12-13") == std::nullopt);
  REQUIRE(parse_rfc3339("not a date") == std::nullopt);
}

TEST_CASE("support::rfc3339 input accepts the relaxed forms chrono accepts") {
  using namespace std::chrono;
  using eros::core::parse_rfc3339;
  const Timestamp base = base_time();
  // A lower-case t or a space separates date and time.
  REQUIRE(parse_rfc3339("2026-12-13t06:35:31Z") == base);
  REQUIRE(parse_rfc3339("2026-12-13 06:35:31Z") == base);
  // Fields need no padding, and spaces may sit between components.
  REQUIRE(parse_rfc3339("2026-12-13T6:35:31Z") == base);
  REQUIRE(parse_rfc3339("2026-1-2T3:4:5Z") == sys_days{2026y / 1 / 2} + 3h + 4min + 5s);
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
  REQUIRE(parse_rfc3339("2026-12-13T06:35:31.1234567899Z") == base + 123456789ns);
  // A signed year takes any number of digits; an unsigned one takes four.
  REQUIRE(parse_rfc3339("+002026-12-13T06:35:31Z") == base);
  // The 60th second is the first of the next minute.
  const Timestamp new_year = sys_days{2027y / 1 / 1};
  REQUIRE(parse_rfc3339("2026-12-31T23:59:60Z") == new_year);
  REQUIRE(parse_rfc3339("2026-12-31T23:59:60.25Z") == new_year + 250ms);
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

TEST_CASE("support::rfc3339 input is bounded by the nanosecond clock") {
  using namespace std::chrono;
  using eros::core::parse_rfc3339;
  REQUIRE(parse_rfc3339("2262-04-11T23:47:16.854775807Z") == Timestamp::max());
  REQUIRE(parse_rfc3339("1677-09-21T00:12:43.145224192Z") == Timestamp::min());
  REQUIRE(parse_rfc3339("2262-04-11T23:47:16.854775808Z") == std::nullopt);
  REQUIRE(parse_rfc3339("1677-09-21T00:12:43.145224191Z") == std::nullopt);
  REQUIRE(parse_rfc3339("2262-04-11T23:47:17Z") == std::nullopt);
  REQUIRE(parse_rfc3339("9999-12-31T23:59:59Z") == std::nullopt);
  REQUIRE(parse_rfc3339("0000-01-01T00:00:00Z") == std::nullopt);
  REQUIRE(parse_rfc3339("-2026-12-13T06:35:31Z") == std::nullopt);
  REQUIRE(parse_rfc3339("+99999999999999-12-13T06:35:31Z") == std::nullopt);
}

TEST_CASE("support::rfc3339 round-trips every precision") {
  using namespace std::chrono;
  using eros::core::format_rfc3339;
  using eros::core::parse_rfc3339;
  const Timestamp base = base_time();
  for (const Timestamp t : {
           base,
           base + 1ns,
           base + 120ms,
           base + 123456us,
           base + 123456789ns,
           Timestamp{},
           Timestamp{} - 1ns,
           Timestamp::min(),
           Timestamp::max(),
       }) {
    REQUIRE(parse_rfc3339(format_rfc3339(t)) == t);
  }
}

TEST_CASE("support::timestamp json round-trips as a string") {
  using namespace std::chrono;
  const Timestamp base = base_time();
  const Json j = base + 123ms;
  REQUIRE(j.dump() == "\"2026-12-13T06:35:31.123Z\"");
  REQUIRE(j.get<Timestamp>() == base + 123ms);
  REQUIRE(Json("2026-12-13T14:35:31.123+08:00").get<Timestamp>() == base + 123ms);
  REQUIRE_THROWS_AS(Json(42).get<Timestamp>(), Json::exception);
  REQUIRE_THROWS_AS(Json(nullptr).get<Timestamp>(), Json::exception);
  REQUIRE_THROWS_AS(Json("2026-12-13").get<Timestamp>(), Json::exception);
}

TEST_CASE("support::utc_now reads the system clock") {
  using namespace std::chrono;
  const Timestamp before = time_point_cast<eros::core::Duration>(system_clock::now());
  const Timestamp now = eros::core::utc_now();
  const Timestamp after = time_point_cast<eros::core::Duration>(system_clock::now());
  REQUIRE(before <= now);
  REQUIRE(now <= after);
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

TEST_CASE("support::uuid orders by bytes") {
  const Uuid low = uuid("00000000-0000-0000-0000-000000000001");
  const Uuid high = uuid("01000000-0000-0000-0000-000000000000");
  REQUIRE(Uuid::nil() < low);
  REQUIRE(low < high);
  REQUIRE(high != low);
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
