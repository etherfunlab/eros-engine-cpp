// SPDX-License-Identifier: MIT
#pragma once

// The private items of `pde` that its tests call.

#include "eros/core/events.hpp"
#include "eros/core/types.hpp"

#include <optional>

namespace eros::core {

inline constexpr double ENERGY_COST_REPLY = 0.05;
inline constexpr double ENERGY_COST_GHOST = 0.0;

// The card key an action reads in the taste roll: `dance` for an `ask_dancing` or a
// `dance_together`, `naturism` for a naturism-group together action (the naked dance included) or
// an `ask_wear` of the group, `risky` for a thrill-group together action and an `ask_wear` of the
// group. A `bet` reads `bet` when it is `love` or `dislike`, `risky` otherwise (spec
// 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §2.2). A `play_mahjong` or
// `play_poker` reads `bet` when it is `love` or `dislike` and nothing otherwise, never `risky`; a
// `challenge_cooking` reads none (spec
// 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md §5). A
// `tip`, and a `give` of a valuable, read `love` for a persona who `loves_money` (§2.3). A
// `sex_together` without protection reads `risky` and `is_virgin` together (`unprotected_taste`);
// with protection it reads none. An `ask_wear` of `underwear` reads `underwear` when it is `love`
// or `dislike` and `naturism` otherwise, and one of `lingerie` reads `underwear` when it is `love`
// or `dislike` and nothing otherwise (spec 2026-12-09-card-v1-6-1-design.md §5.5); in
// `no_underwear` neither ask gets here, the world refusing both first (`world_ruled_out`; spec
// 2026-12-10-one-pass-over-the-worlds-the-nature-class-world-rules-four-give-items-and-two-life-
// events-design.md §5.3). A `fight_together` or `spar_together` reads `fighting` when it is `love`
// or `dislike`, `risky` otherwise, and a `camp_together` reads `camping` (spec
// 2026-12-09-world-classes-six-together-actions-leaf-makeup-thunder-design.md §5). A
// `commit_crime_together` reads `love` for a persona who `loves_stealing`, in place of `risky`
// (spec 2026-12-10-card-v1-7-composite-worlds-world-system-follows-the-card-and-four-keys-
// design.md §4). A `surf_together`, a `windsurf_together` or a `scuba_dive_together` reads
// `sea_activities` when it is `love` or `dislike`, `risky` otherwise; a `swim_together` reads
// `water` when it is `love` or `dislike`; a `give` of `jewelry`, `necklace` or `gem`, ahead of
// `loves_money`, and an `ask_wear_accessory` of `necklace` or `earrings` read `jewelry` when it is
// `love` or `dislike` (spec
// 2026-12-13-five-accessories-shoes-six-card-keys-two-worlds-windsurf-five-life-events-served-
// model-and-card-v1-7-3-design.md §6). An action her fear covers (`fears`) reads one step lower
// than it would, and as a `dislike` when it reads none (§2.4). nullopt for every other action.
std::optional<Taste> taste_of(const UserAction& action, const PersonaTraits& persona);

} // namespace eros::core
