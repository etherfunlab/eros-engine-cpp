// SPDX-License-Identifier: MIT
#include "prompt/memory_hygiene.hpp"

#include "eros/core/text.hpp"

#include <algorithm>
#include <array>
#include <cstddef>

namespace eros::server::memory_hygiene {

namespace {

#include "prompt/lowercase_table.inc"

// Decide whether to keep `raw`; on keep, record its normalised form in `kept`.
bool keep_item(std::string_view raw, std::vector<std::string>& kept) {
  std::string n = normalize(raw);
  if (n.empty() || std::ranges::find(kept, n) != kept.end()) {
    return false;
  }
  kept.push_back(std::move(n));
  return true;
}

} // namespace

std::string to_lowercase(char32_t c) {
  std::string out;
  if (c == U'\u0130') {
    core::push_char(out, U'i');
    core::push_char(out, U'\u0307');
    return out;
  }
  const auto* const entry =
      std::ranges::lower_bound(LOWERCASE, c, {}, &std::pair<char32_t, char32_t>::first);
  core::push_char(out, entry != LOWERCASE.end() && entry->first == c ? entry->second : c);
  return out;
}

std::string normalize(std::string_view s) {
  s = core::trim(s);
  for (const std::string_view label : {std::string_view{"用户："}, std::string_view{"AI："}}) {
    if (s.starts_with(label)) {
      s.remove_prefix(label.size());
      break;
    }
  }
  std::string out;
  out.reserve(s.size());
  bool prev_ws = false;
  for (std::size_t pos = 0; pos < s.size();) {
    const char32_t ch = core::next_char(s, pos);
    if (core::is_whitespace(ch)) {
      if (!prev_ws && !out.empty()) {
        out.push_back(' ');
      }
      prev_ws = true;
    } else {
      out += to_lowercase(ch);
      prev_ws = false;
    }
  }
  while (out.ends_with(' ')) {
    out.pop_back();
  }
  return out;
}

std::pair<ProfileGroups, std::vector<std::string>>
prune_recalled(ProfileGroups profile_groups, std::vector<std::string> relationship_facts) {
  std::vector<std::string> kept_norm;
  for (auto& group : profile_groups) {
    std::vector<std::string> items;
    for (std::string& raw : group.second) {
      if (keep_item(raw, kept_norm)) {
        items.push_back(std::move(raw));
      }
    }
    group.second = std::move(items);
  }
  std::vector<std::string> pruned_rel;
  for (std::string& raw : relationship_facts) {
    if (keep_item(raw, kept_norm)) {
      pruned_rel.push_back(std::move(raw));
    }
  }
  return {std::move(profile_groups), std::move(pruned_rel)};
}

} // namespace eros::server::memory_hygiene
