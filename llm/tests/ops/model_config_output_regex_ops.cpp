// SPDX-License-Identifier: MIT
// `model_config.*` output-strip rules. The shapes are described in
// `tools/llm-golden/src/ops/model_config_output_regex.rs`.

#include "eros/llm/output_regex.hpp"

#include "support/case_rules.hpp"
#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <utility>
#include <vector>

namespace eros::llm::testing {

namespace {

using core::Json;
using core::Value;

OpTable model_config_output_regex_ops() {
  OpTable ops;
  ops["model_config.OutputRegexRule"] = [](const Value& input, CaseContext&) {
    try {
      const auto rule = Json(input).get<model_config::OutputRegexRule>();
      return ok(Value::object({
          {"models", rule.models},
          {"pattern", rule.pattern},
          {"replacement", rule.replacement ? Value(*rule.replacement) : Value(nullptr)},
      }));
    } catch (const Json::exception&) {
      return error("Serde");
    }
  };
  ops["model_config.CompiledRegexRule"] = [](const Value& input, CaseContext&) {
    const auto rule = compile_rule(input);
    if (!rule) {
      return refused();
    }
    return ok(Value::object({
        {"models", rule->models},
        {"regex", std::string{rule->regex.as_str()}},
        {"replacement", rule->replacement},
    }));
  };
  ops["model_config.apply_output_regex"] = [](const Value& input, CaseContext&) {
    std::vector<model_config::CompiledRegexRule> rules;
    for (const Value& rule : input.at("rules")) {
      auto compiled = compile_rule(rule);
      if (!compiled) {
        return refused();
      }
      rules.push_back(std::move(*compiled));
    }
    const auto outcome =
        model_config::apply_output_regex(rules, input.at("model_id").get_ref<const std::string&>(),
                                         input.at("text").get_ref<const std::string&>());
    return ok(Value::object({
        {"cleaned", outcome.cleaned},
        {"matched_rules", outcome.matched_rules},
    }));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::model_config_output_regex") {
  run_area("model_config_output_regex", model_config_output_regex_ops());
}

} // namespace eros::llm::testing
