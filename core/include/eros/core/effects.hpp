// SPDX-License-Identifier: MIT
#pragma once

// What an accepted `give` keeps doing to the persona over the turns after it (spec
// 2026-10-12-given-item-lingering-effects-design.md §4; curves keyed by shape, spec
// 2026-10-13-give-categories-design.md §3).

#include "eros/core/json.hpp"
#include "eros/core/types_fwd.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace eros::core {

// Turns an effect lasts at most.
inline constexpr std::size_t MAX_STEPS = 5;

// Whether `item` is a valuable: no curve, so it never lingers. What a `loves_money` persona takes
// readily beside a `tip` (spec 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md
// §2.3).
bool is_valuable(GivenItem item);

// Where a step sits on its row (§4.2).
enum class EffectPhase : std::uint8_t { Rising, Peak, Fading };

void to_json(Json& j, EffectPhase value);
void from_json(const Json& j, EffectPhase& value);

// One accepted give still at work on this turn. The serde shape is the `body_state` frame's element
// and is persisted in a voice call's snapshot.
struct ActiveEffect {
  GivenItem item;
  std::optional<std::string> name;
  std::uint8_t quantity;
  // 1-4.
  std::uint8_t level;
  EffectPhase phase;
  // This turn's step k, 1-based.
  std::uint8_t step;
  // How many turns the effect lasts, `min(quantity, 5)`.
  std::uint8_t steps;

  bool operator==(const ActiveEffect&) const = default;
};

void to_json(Json& j, const ActiveEffect& value);
void from_json(const Json& j, ActiveEffect& value);

// The curve row for an item and a quantity. Empty for quantity 0 and for every valuable.
std::span<const std::uint8_t> curve(GivenItem item, std::uint8_t quantity);

// `prior` holds the turns before the current one, newest first: the action each turn carried if it
// was accepted, else nullopt. Returns the active effects, newest first (§3). A habit action counts
// as a give of one of its item (spec 2026-11-23-twelve-together-actions-and-propose-design.md §5).
std::vector<ActiveEffect> active_effects(std::span<const std::optional<UserAction>> prior);

} // namespace eros::core
