// SPDX-License-Identifier: MIT
#include "eros/llm/output_regex.hpp"

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
#include "eros/llm/regex.hpp"

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::model_config {

void from_json(const core::Json& j, OutputRegexRule& value) {
  using core::detail::Fields;
  value = core::detail::read_struct(j, [](Fields& fields) {
    return OutputRegexRule{
        .models = fields.required<std::vector<std::string>>("models"),
        .pattern = fields.required<std::string>("pattern"),
        .replacement = fields.defaulted_option<std::string>("replacement"),
    };
  });
}

RegexStripOutcome apply_output_regex(std::span<const CompiledRegexRule> rules,
                                     std::string_view model_id, std::string_view text) {
  std::string cleaned{text};
  std::vector<std::size_t> matched_rules;
  for (std::size_t i = 0; i < rules.size(); ++i) {
    const CompiledRegexRule& rule = rules[i];
    if (!std::ranges::any_of(rule.models,
                             [model_id](const std::string& m) { return m == model_id; })) {
      continue;
    }
    std::string next = rule.regex.replace_all(cleaned, rule.replacement);
    if (next != cleaned) {
      matched_rules.push_back(i);
      cleaned = std::move(next);
    }
  }
  if (!matched_rules.empty() && core::trim(cleaned).empty()) {
    cleaned.clear();
  }
  return RegexStripOutcome{
      .cleaned = std::move(cleaned),
      .matched_rules = std::move(matched_rules),
  };
}

} // namespace eros::llm::model_config
