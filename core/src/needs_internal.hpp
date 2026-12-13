// SPDX-License-Identifier: MIT
#pragma once

// The private items of `needs` that its tests call.

#include "eros/core/needs.hpp"
#include "eros/core/types_fwd.hpp"

#include <cstdint>
#include <optional>
#include <utility>

namespace eros::core {

// Where `indulgence` settles and how fast, by how many habits are `true` (spec 2026-10-28 §2.2):
// the more she uses, the sooner the urge returns. Three or more share the fastest pace.
std::pair<NeedLevel, double> indulgence_drift(Habits habits);

// What an accepted give of `item` does to (social, indulgence), in levels (spec 2026-10-30 §2.1,
// 2026-11-08 §3, 2026-11-16 §4.2): tobacco, drink, weed, a dish, a dessert and an ice treat loosen
// her up; medicine and coffee do the opposite. nullopt for an item that moves nothing, plain food
// and soup included.
std::optional<std::pair<std::int8_t, std::int8_t>> give_move(GivenItem item);

} // namespace eros::core
