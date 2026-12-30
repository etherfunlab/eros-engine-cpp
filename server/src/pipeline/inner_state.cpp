// SPDX-License-Identifier: MIT
#include "pipeline/inner_state.hpp"

#include "eros/core/text.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

namespace eros::server::pipeline {

namespace {

constexpr std::size_t INNER_STATE_MAX_CHARS = 200;

// `char::is_control`: the C0 and C1 controls and DEL.
bool is_control(char32_t c) { return c < 0x20 || (c >= 0x7F && c <= 0x9F); }

} // namespace

std::string sanitize_inner_state(std::string_view raw) {
  std::string out;
  std::size_t chars = 0;
  bool space_due = false;
  for (std::size_t start = 0; start < raw.size();) {
    const std::size_t end = std::min(raw.find('\n', start), raw.size());
    const std::string_view line = core::trim(raw.substr(start, end - start));
    start = end + 1;
    if (line.starts_with('[') || line.starts_with("---") || line.starts_with('#')) {
      continue;
    }
    for (std::size_t pos = 0; pos < line.size();) {
      const char32_t c = core::next_char(line, pos);
      if (c == U'[' || c == U']' || is_control(c)) {
        continue;
      }
      if (core::is_whitespace(c)) {
        space_due = !out.empty();
        continue;
      }
      // The space and the character after it each count towards the limit.
      if (space_due) {
        if (++chars > INNER_STATE_MAX_CHARS) {
          return out;
        }
        out += ' ';
        space_due = false;
      }
      if (++chars > INNER_STATE_MAX_CHARS) {
        return out;
      }
      core::push_char(out, c);
    }
    // Lines are joined with a space.
    space_due = !out.empty();
  }
  return out;
}

} // namespace eros::server::pipeline
