// SPDX-License-Identifier: MIT
#include "eros/llm/openrouter_types.hpp"

#include "eros/core/text.hpp"

#include <cstddef>
#include <string>
#include <string_view>

namespace eros::llm::openrouter {

std::string clean_response(std::string_view raw) {
  std::string_view s = core::trim(raw);

  // Remove a leading ```...``` fence if present.
  if (s.starts_with("```")) {
    const std::string_view stripped = s.substr(3);
    // Drop the language tag if any (e.g. ```text).
    const std::size_t newline = stripped.find('\n');
    const std::string_view after_lang =
        newline == std::string_view::npos ? stripped : stripped.substr(newline + 1);
    const std::size_t fence = after_lang.rfind("```");
    s = core::trim(fence == std::string_view::npos ? after_lang : after_lang.substr(0, fence));
  }

  // Strip surrounding quotes ("reply" or 「reply」).
  s = core::trim_matches(core::trim(s), [](char32_t c) { return c == U'"'; });
  s = core::trim_matches(s, [](char32_t c) { return c == U'「' || c == U'」'; });

  return std::string{s};
}

} // namespace eros::llm::openrouter
