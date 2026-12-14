// SPDX-License-Identifier: MIT
#pragma once

// The output-strip rules of `[tasks.chat_companion].output_regex`: deterministic regular-expression
// rewrites of an assistant reply, applied to the replies of the models a rule names.

#include "eros/core/json.hpp"
#include "eros/llm/regex.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eros::llm::model_config {

// One output-strip rule as the configuration file spells it. Applied to the assistant reply
// produced by any model in `models`. `replacement` substitutes for each match; none means `""`
// (delete).
struct OutputRegexRule {
  std::vector<std::string> models;
  std::string pattern;
  std::optional<std::string> replacement = std::nullopt;

  bool operator==(const OutputRegexRule&) const = default;
};

void from_json(const core::Json& j, OutputRegexRule& value);

// A rule compiled and ready to apply; `replacement` is `""` for delete.
struct CompiledRegexRule {
  std::vector<std::string> models;
  regex::Regex regex;
  std::string replacement;
};

// The result of applying the rules to one reply. `matched_rules` lists the indices of the rules
// that changed the text (none: unchanged).
struct RegexStripOutcome {
  std::string cleaned;
  std::vector<std::size_t> matched_rules;

  bool operator==(const RegexStripOutcome&) const = default;
};

// Applies every rule whose `models` contains `model_id`, in declaration order. A reply that is
// entirely an artifact strips to an empty string and the match is still reported. A result that
// is only white space after some rule matched becomes empty, so that the caller shows no bubble;
// an untouched white-space reply is left as it is.
RegexStripOutcome apply_output_regex(std::span<const CompiledRegexRule> rules,
                                     std::string_view model_id, std::string_view text);

} // namespace eros::llm::model_config
