// SPDX-License-Identifier: MIT
#include "prompt/repetition.hpp"

#include "eros/core/text.hpp"
#include "eros/core/uuid.hpp"

#include <algorithm>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::repetition {

namespace {

// The characters that end a sentence.
constexpr std::u32string_view SENTENCE_DELIMS = U"。！？\n…!?~";

// The byte range of the first code point of `text` that is one of `set`; empty at the end of
// `text` when there is none.
std::pair<std::size_t, std::size_t> find_any(std::string_view text, std::u32string_view set) {
  for (std::size_t pos = 0; pos < text.size();) {
    const std::size_t start = pos;
    if (set.contains(core::next_char(text, pos))) {
      return {start, pos};
    }
  }
  return {text.size(), text.size()};
}

// `line.split_whitespace().join(" ")`.
std::string collapse_whitespace(std::string_view line) {
  std::string out;
  bool gap = false;
  for (std::size_t pos = 0; pos < line.size();) {
    const std::size_t start = pos;
    if (core::is_whitespace(core::next_char(line, pos))) {
      gap = !out.empty();
      continue;
    }
    if (gap) {
      out.push_back(' ');
      gap = false;
    }
    out.append(line.substr(start, pos - start));
  }
  return out;
}

} // namespace

std::string strip_leading_sentence(std::string_view text) {
  std::string_view rest = text;
  for (;;) {
    const auto [end, next] = find_any(rest, SENTENCE_DELIMS);
    const std::string_view segment = rest.substr(0, end);
    const std::string_view after = rest.substr(next);
    if (!core::trim(segment).empty()) {
      return std::string{core::trim(after)};
    }
    if (after.empty()) {
      return {};
    }
    rest = after;
  }
}

std::string strip_action_blocks(std::string_view text) {
  std::string kept;
  std::string_view rest = text;
  for (;;) {
    const auto [open, inside] = find_any(rest, U"(（");
    if (open == rest.size()) {
      break;
    }
    const std::string_view after_open = rest.substr(inside);
    const auto [close, next] = find_any(after_open, U")）");
    if (close != after_open.size() && close > 0 &&
        core::char_count(after_open.substr(0, close)) <= 120) {
      kept.append(rest.substr(0, open));
      rest = after_open.substr(next);
    } else {
      // An empty, unclosed or oversized pair is no action block.
      kept.append(rest.substr(0, inside));
      rest = after_open;
    }
  }
  kept.append(rest);

  std::string out;
  std::string_view lines = kept;
  for (;;) {
    const std::size_t end = std::min(lines.find('\n'), lines.size());
    const std::string line = collapse_whitespace(lines.substr(0, end));
    if (!line.empty()) {
      if (!out.empty()) {
        out.push_back('\n');
      }
      out.append(line);
    }
    if (end == lines.size()) {
      return out;
    }
    lines.remove_prefix(end + 1);
  }
}

std::pair<std::vector<Injected>, EchoStats> cancel_echo(std::vector<Injected> msgs,
                                                        const core::Uuid& current_id) {
  std::map<std::string, std::size_t, std::less<>> counts;
  for (const Injected& m : msgs) {
    if (!core::trim(m.text).empty()) {
      ++counts[m.text];
    }
  }
  EchoStats stats;
  for (const auto& [text, count] : counts) {
    if (count > 1) {
      ++stats.groups;
      stats.max_occ = std::max(stats.max_occ, count);
    }
  }
  stats.dropped = std::erase_if(msgs, [&](const Injected& m) {
    const auto found = counts.find(m.text);
    return m.id != current_id && found != counts.end() && found->second > 1;
  });
  stats.kept = msgs.size();
  return {std::move(msgs), stats};
}

} // namespace eros::server::repetition
