// SPDX-License-Identifier: MIT
#include "eros/store/repo/lib.hpp"

#include "eros/core/json.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace repo = eros::store::repo;
using eros::core::Value;

TEST_CASE("repo_lib::parse_error_payload") {
  CHECK(repo::parse_error_payload("no {json") == Value{{"raw", "no {json"}});
  CHECK(repo::parse_error_payload("") == Value{{"raw", ""}});
  // Characters are counted, not bytes.
  std::string kept;
  for (std::size_t i = 0; i < repo::RAW_PAYLOAD_MAX_CHARS; ++i) {
    kept += "字";
  }
  CHECK(repo::parse_error_payload(kept) == Value{{"raw", kept}});
  CHECK(repo::parse_error_payload(kept + "尾") == Value{{"raw", kept}});
}

TEST_CASE("repo_lib::existing_keys") {
  CHECK(repo::existing_keys(std::nullopt).empty());
  CHECK(repo::existing_keys(std::optional<Value>(Value::array({"a"}))).empty());
  const Value profile{{"occupation", "nurse"}, {"likes", Value::array({"tea"})}};
  CHECK(repo::existing_keys(std::optional<Value>(profile)) ==
        std::vector<std::string>{"likes", "occupation"});
}
