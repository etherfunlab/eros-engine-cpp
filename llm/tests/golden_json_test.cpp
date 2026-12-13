// SPDX-License-Identifier: MIT
#include "support/golden_json.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <limits>
#include <optional>
#include <string>

using namespace std::chrono_literals;
using eros::core::Value;
using eros::llm::testing::golden_duration;
using eros::llm::testing::golden_f32;
using eros::llm::testing::golden_f64;
using eros::llm::testing::golden_optional;

TEST_CASE("golden_json::non-finite floats are tagged") {
  REQUIRE(golden_f64(std::nan("")).dump() == R"({"$f64":"nan"})");
  REQUIRE(golden_f64(std::numeric_limits<double>::infinity()).dump() == R"({"$f64":"inf"})");
  REQUIRE(golden_f64(-std::numeric_limits<double>::infinity()).dump() == R"({"$f64":"-inf"})");
  REQUIRE(golden_f32(std::numeric_limits<float>::quiet_NaN()).dump() == R"({"$f64":"nan"})");
  REQUIRE(golden_f32(-std::numeric_limits<float>::infinity()).dump() == R"({"$f64":"-inf"})");
}

TEST_CASE("golden_json::finite floats stay floats") {
  REQUIRE(golden_f64(1.5).dump() == "1.5");
  REQUIRE(golden_f64(2.0).dump() == "2.0");
  REQUIRE(golden_f64(-0.0).dump() == "-0.0");
}

TEST_CASE("golden_json::an f32 is its exact double") {
  REQUIRE(golden_f32(0.7F).dump() == "0.699999988079071");
  REQUIRE(golden_f32(0.5F).dump() == "0.5");
}

TEST_CASE("golden_json::a duration is secs and nanos") {
  REQUIRE(golden_duration(5s + 7ns).dump() == R"({"nanos":7,"secs":5})");
  REQUIRE(golden_duration(0ns).dump() == R"({"nanos":0,"secs":0})");
  REQUIRE(golden_duration(1500ms).dump() == R"({"nanos":500000000,"secs":1})");
}

TEST_CASE("golden_json::an optional is null or its value") {
  REQUIRE(golden_optional(std::optional<int>{}).dump() == "null");
  REQUIRE(golden_optional(std::optional<std::string>{"x"}).dump() == R"("x")");
  REQUIRE(golden_optional(std::optional<float>{0.7F}, golden_f32).dump() == "0.699999988079071");
  REQUIRE(golden_optional(std::optional<float>{}, golden_f32).dump() == "null");
}
