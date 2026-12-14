// SPDX-License-Identifier: MIT
#include "eros/llm/byok.hpp"

#include "eros/llm/regex.hpp"

#include <string_view>

namespace eros::llm::byok {

bool replacement_is_non_growing(std::string_view pattern, std::string_view replacement) {
  if (replacement.contains('$')) {
    return false;
  }
  const auto hir = regex::parse(pattern);
  if (!hir) {
    return false;
  }
  const auto shortest = hir->properties().minimum_len;
  return !shortest || replacement.size() <= *shortest;
}

} // namespace eros::llm::byok
