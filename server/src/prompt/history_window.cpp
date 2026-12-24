// SPDX-License-Identifier: MIT
#include "prompt/history_window.hpp"

#include "eros/core/text.hpp"

#include <algorithm>
#include <array>
#include <optional>

namespace eros::server::history_window {

namespace {

// Field count at or above which no extra rows are injected.
constexpr std::size_t FULL_ENOUGH = 7;

// Extra rows added per field below `FULL_ENOUGH`.
constexpr std::size_t ROWS_PER_MISSING_FIELD = 2;

} // namespace

std::size_t filled_field_count(const store::repo::character_insight::CharacterInsightsRow* row) {
  if (row == nullptr) {
    return 0;
  }
  const std::array text = {
      &row->location,        &row->occupation, &row->current_situation, &row->desires,
      &row->vulnerabilities, &row->habits,     &row->personal_values,
  };
  const auto filled = std::ranges::count_if(
      text, [](const auto* v) { return v->has_value() && !core::trim(**v).empty(); });
  const std::array arrays = {&row->likes, &row->dislikes, &row->relationships};
  const auto non_empty = std::ranges::count_if(arrays, [](const auto* v) { return !v->empty(); });
  return static_cast<std::size_t>(filled + non_empty);
}

std::size_t window_extra(std::size_t filled) {
  return (filled >= FULL_ENOUGH ? 0 : FULL_ENOUGH - filled) * ROWS_PER_MISSING_FIELD;
}

std::vector<Injected> select_window(std::vector<Injected> msgs, const core::Uuid& current_id,
                                    std::size_t extra) {
  std::optional<std::size_t> cur;
  for (std::size_t i = 0; i < msgs.size(); ++i) {
    if (msgs[i].id == current_id) {
      cur = i;
      break;
    }
  }
  std::vector<bool> keep(msgs.size(), false);
  if (cur) {
    keep[*cur] = true;
  }
  const std::size_t search_end = cur.value_or(msgs.size());
  for (std::size_t u = search_end; u > 0; --u) {
    if (msgs[u - 1].role == "user") {
      for (std::size_t k = u - 1; k < search_end; ++k) {
        keep[k] = true;
      }
      break;
    }
  }
  const auto kept = static_cast<std::size_t>(std::ranges::count(keep, true));
  const std::size_t protected_prior = kept - (cur ? 1 : 0);
  std::size_t budget =
      extra + (protected_prior >= PROTECTED_PRIOR ? 0 : PROTECTED_PRIOR - protected_prior);
  for (std::size_t i = keep.size(); i > 0 && budget > 0; --i) {
    if (keep[i - 1]) {
      continue;
    }
    keep[i - 1] = true;
    --budget;
  }
  std::vector<Injected> out;
  for (std::size_t i = 0; i < msgs.size(); ++i) {
    if (keep[i]) {
      out.push_back(std::move(msgs[i]));
    }
  }
  return out;
}

} // namespace eros::server::history_window
