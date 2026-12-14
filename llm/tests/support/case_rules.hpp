// SPDX-License-Identifier: MIT
#pragma once

// The output-strip rules of a golden case: `{"models": [...], "pattern": ..., "replacement"?:
// ...}`, compiled as `compile_output_regex` does (`Regex::new`; no replacement is `""`).

#include "eros/core/json.hpp"
#include "eros/llm/output_regex.hpp"
#include "eros/llm/regex.hpp"

#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::testing {

// A pattern outside the subset is `nullopt`; one that does not compile otherwise is a mistake in
// the case.
inline std::optional<model_config::CompiledRegexRule> compile_rule(const core::Value& rule) {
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

} // namespace eros::llm::testing
