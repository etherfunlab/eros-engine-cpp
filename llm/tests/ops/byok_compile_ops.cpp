// SPDX-License-Identifier: MIT
// `byok.compile_pattern`: an end user's pattern compiled under the BYOK size limit. The shapes are
// described in `tools/llm-golden/src/ops/byok_compile.rs`.

#include "eros/llm/byok.hpp"
#include "eros/llm/regex.hpp"

#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <type_traits>
#include <variant>

namespace eros::llm::testing {

namespace {

using core::Value;

OpTable byok_compile_ops() {
  OpTable ops;
  ops["byok.compile_pattern"] = [](const Value& input, CaseContext&) {
    const auto compiled = byok::compile_pattern(input.get_ref<const std::string&>());
    if (compiled) {
      return ok(std::string{compiled->as_str()});
    }
    return std::visit(
        [&compiled](const auto& e) -> OpResult {
          using E = std::decay_t<decltype(e)>;
          if constexpr (std::is_same_v<E, regex::Error::Refused>) {
            return refused();
          } else if constexpr (std::is_same_v<E, regex::Error::Syntax>) {
            return error("Syntax", regex::to_string(compiled.error()));
          } else {
            return error("CompiledTooBig", regex::to_string(compiled.error()));
          }
        },
        compiled.error().value);
  };
  return ops;
}

} // namespace

TEST_CASE("golden::byok_compile") { run_area("byok_compile", byok_compile_ops()); }

} // namespace eros::llm::testing
