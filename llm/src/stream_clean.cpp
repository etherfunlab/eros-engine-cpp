// SPDX-License-Identifier: MIT
#include "eros/llm/stream_clean.hpp"

#include "eros/core/text.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <string>
#include <string_view>

namespace eros::llm::stream_clean {

namespace {

// The code points a cleaned text may still lose at its end.
bool is_unstable_tail(char32_t c) {
  return core::is_whitespace(c) || c == U'"' || c == U'「' || c == U'」' || c == U'`';
}

} // namespace

void StreamCleaner::push(std::string_view chunk) { acc_.append(chunk); }

std::string StreamCleaner::full_clean() const {
  return openrouter::clean_response(core::trim(acc_));
}

std::string StreamCleaner::stable() const {
  const std::string_view t = core::trim_start(acc_);
  if (t.starts_with("```")) {
    const std::string_view rest = t.substr(3);
    const std::size_t newline = rest.find('\n');
    // No newline yet: still inside (or before) the language-tag line, which could still turn out
    // to be plain fenced content.
    if (newline == std::string_view::npos) {
      return {};
    }
    // A newline but nothing (or only white space) after it: `full_clean()`'s own trim would eat
    // that boundary newline and make `clean_response` misparse the tag line itself as the fenced
    // body. Hold back until real body bytes arrive.
    if (core::trim(rest.substr(newline + 1)).empty()) {
      return {};
    }
  }
  const std::string cleaned = full_clean();
  return std::string{core::trim_end_matches(cleaned, is_unstable_tail)};
}

} // namespace eros::llm::stream_clean
