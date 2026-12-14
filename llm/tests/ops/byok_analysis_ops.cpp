// SPDX-License-Identifier: MIT
// `byok.*` analysis: the module's constants and `replacement_is_non_growing`. The shapes are
// described in `tools/llm-golden/src/ops/byok_analysis.rs`.

#include "eros/llm/byok.hpp"
#include "eros/llm/regex.hpp"

#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <variant>

namespace eros::llm::testing {

namespace {

using core::Value;

OpTable byok_analysis_ops() {
  OpTable ops;
  ops["byok.constants"] = [](const Value& /*input*/, CaseContext&) {
    return ok(Value::object({
        {"AUDIT_LABEL", byok::AUDIT_LABEL},
        {"REGEX_SIZE_LIMIT", byok::REGEX_SIZE_LIMIT},
    }));
  };
  ops["byok.replacement_is_non_growing"] = [](const Value& input, CaseContext&) {
    const auto& pattern = input.at("pattern").get_ref<const std::string&>();
    // A refused pattern admits no replacement, as an invalid one does; the case answers `refused`
    // there.
    const auto parsed = regex::parse(pattern);
    if (!parsed && std::holds_alternative<regex::Error::Refused>(parsed.error().value)) {
      return refused();
    }
    return ok(byok::replacement_is_non_growing(
        pattern, input.at("replacement").get_ref<const std::string&>()));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::byok_analysis") { run_area("byok_analysis", byok_analysis_ops()); }

} // namespace eros::llm::testing
