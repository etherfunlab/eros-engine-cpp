// SPDX-License-Identifier: MIT
#include "cli.hpp"
#include "eros/server/build_info.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <initializer_list>
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using eros::server::build_info::kUpstreamTag;
using eros::server::build_info::kVersion;

struct Outcome {
  int status;
  std::string out;
  std::string err;
};

Outcome call(std::initializer_list<std::string_view> words) {
  const std::vector<std::string_view> args(words);
  std::ostringstream out;
  std::ostringstream err;
  const int status = eros::server::run(args, out, err);
  return {.status = status, .out = out.str(), .err = err.str()};
}

constexpr std::string_view kUsage = "usage: eros-engine-cpp --version\n";

} // namespace

TEST_CASE("build info carries a bare upstream tag") {
  REQUIRE(std::regex_match(std::string{kUpstreamTag}, std::regex{R"(v\d+\.\d+\.\d+)"}));
  REQUIRE(std::regex_match(std::string{kVersion}, std::regex{R"(\d+\.\d+\.\d+)"}));
}

TEST_CASE("the version flag prints name, version and upstream tag") {
  const auto got = call({"--version"});
  REQUIRE(got.status == 0);
  REQUIRE(got.out == std::format("eros-engine-cpp {} (eros-engine {})\n", kVersion, kUpstreamTag));
  REQUIRE(got.err.empty());
}

TEST_CASE("no arguments prints usage and fails") {
  const auto got = call({});
  REQUIRE(got.status == 2);
  REQUIRE(got.out.empty());
  REQUIRE(got.err == kUsage);
}

TEST_CASE("an unknown subcommand is named") {
  const auto got = call({"frobnicate"});
  REQUIRE(got.status == 2);
  REQUIRE(got.out.empty());
  REQUIRE(got.err == std::string{"unknown subcommand: frobnicate\n"} + std::string{kUsage});
}

TEST_CASE("the version flag takes no further arguments") {
  const auto got = call({"--version", "x"});
  REQUIRE(got.status == 2);
  REQUIRE(got.out.empty());
  REQUIRE(got.err == kUsage);
}
