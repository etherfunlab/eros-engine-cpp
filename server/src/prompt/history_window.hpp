// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `history_window.rs`: how many history rows a turn injects. A well-described character
// needs little transcript and a barely-described one more, so the window follows how completely
// `character_insights` is populated. Pure.

#include "eros/core/uuid.hpp"
#include "eros/store/repo/character_insight.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace eros::server::history_window {

// Upstream's `repetition::Injected`: one history row as it will reach the model, the role string
// the provider sees and the exact text that will be sent.
struct Injected {
  // Source `chat_messages.id`, so the current turn is kept by identity rather than by position.
  core::Uuid id;
  std::string role;
  std::string text;

  bool operator==(const Injected&) const = default;
};

// Floor on how many prior rows `select_window` protects, however short the found previous exchange
// is.
inline constexpr std::size_t PROTECTED_PRIOR = 2;

// How many of the ten `character_insights` fields carry a value; a missing row counts as zero.
// Blank strings and empty arrays do not count.
std::size_t filled_field_count(const store::repo::character_insight::CharacterInsightsRow* row);

// Rows to inject beyond the previous exchange: 0 for a fully-described character, up to 14 for one
// the engine knows nothing about.
std::size_t window_extra(std::size_t filled);

// Keep the current turn (by identity), its previous exchange (the newest older `user` row and every
// row between it and the current one), topped up to `PROTECTED_PRIOR` prior rows, and `extra` more
// rows spent newest-first. Order-preserving. An absent `current_id` keeps the newest rows.
std::vector<Injected> select_window(std::vector<Injected> msgs, const core::Uuid& current_id,
                                    std::size_t extra);

} // namespace eros::server::history_window
