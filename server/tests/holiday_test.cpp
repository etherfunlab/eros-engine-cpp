// SPDX-License-Identifier: MIT
// Upstream's `holiday.rs` as far as stage 4 ports it.

#include "prompt/holiday.hpp"

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>

using eros::server::holiday::bounded_raw;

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
