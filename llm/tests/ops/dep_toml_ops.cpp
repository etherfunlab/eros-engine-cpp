// SPDX-License-Identifier: MIT
// `dep.toml.*`: a TOML document as `toml` 0.8.23 reads it. The shapes are described in
// `tools/llm-golden/src/ops/dep_toml.rs`.

#include "toml_bridge.hpp"

#include "eros/core/text.hpp"

#include "support/golden_model_config.hpp"
#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>

namespace eros::llm::testing {

namespace {

using core::Value;

// The input as bytes: a string, or an array of byte values.
std::string bytes_of(const Value& input) {
  if (input.is_string()) {
    return input.get<std::string>();
  }
  std::string bytes;
  for (const Value& b : input) {
    bytes.push_back(static_cast<char>(b.get<std::uint8_t>()));
  }
  return bytes;
}

OpTable dep_toml_ops() {
  OpTable ops;
  ops["dep.toml.parse"] = [](const Value& input, CaseContext&) {
    const std::string text = bytes_of(input);
    if (!core::is_valid_utf8(text)) {
      return error("Utf8");
    }
    const auto parsed = detail::parse_toml(text);
    if (!parsed) {
      return error("TomlDecode", parsed.error());
    }
    return ok(golden_toml(*parsed));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::dep_toml") { run_area("dep_toml", dep_toml_ops()); }

} // namespace eros::llm::testing
