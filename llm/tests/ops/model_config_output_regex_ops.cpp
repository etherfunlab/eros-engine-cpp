// SPDX-License-Identifier: MIT
// `model_config.*` output-strip rules. The shapes are described in
// `tools/llm-golden/src/ops/model_config_output_regex.rs`.

#include "eros/llm/output_regex.hpp"
#include "eros/llm/regex.hpp"

#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::testing {

namespace {

using core::Json;
using core::Value;

// A rule of a case compiled as `compile_output_regex` does: `Regex::new`, no replacement is `""`.
// A pattern outside the subset is `nullopt`; one that does not compile otherwise is a mistake in
// the case.
std::optional<model_config::CompiledRegexRule> compile(const Value& rule) {
  auto regex = regex::Regex::compile(rule.at("pattern").get_ref<const std::string&>());
  if (!regex) {
    if (std::holds_alternative<regex::Error::Refused>(regex.error().value)) {
      return std::nullopt;
    }
    throw std::logic_error("a case rule does not compile: " + regex::to_string(regex.error()));
  }
  return model_config::CompiledRegexRule{
      .models = rule.at("models").get<std::vector<std::string>>(),
      .regex = std::move(*regex),
      .replacement =
          rule.contains("replacement") ? rule.at("replacement").get<std::string>() : std::string{},
  };
}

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
    const auto rule = compile(input);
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
      auto compiled = compile(rule);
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
