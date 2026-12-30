// SPDX-License-Identifier: MIT
#pragma once

// The persona's basic needs: rated by the PDE judge, carried forward in time by the engine (spec
// 2026-10-13-persona-needs-design.md §3).

#include "eros/core/json.hpp"
#include "eros/core/types_fwd.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace eros::core {

// One need's level.
enum class NeedLevel : std::uint8_t { Low, Mid, High };

void to_json(Json& j, NeedLevel value);
void from_json(const Json& j, NeedLevel& value);
// `NeedLevel` as serde's derived `Deserialize` reads it from JSON text.
NeedLevel read_need_level(json::JsonReader& reader);

// The needs at one moment. Stored as a user row's `metadata.needs` and in a voice call's snapshot,
// so the serde shape is a persisted contract. A value stored before `outing` and `indulgence`
// existed reads them as `mid` (spec 2026-10-28-outing-indulgence-needs-and-habits-design.md §2.1);
// one that still carries `hunger` and `stamina` reads with the two keys ignored (spec
// 2026-11-16-remove-hunger-stamina-design.md §4.1).
struct Needs {
  NeedLevel social;
  NeedLevel emotional;
  // `high` wants to go out, `low` wants to stay in.
  NeedLevel outing;
  // `high` craves what she's hooked on: a smoke, a drink, weed, a coffee, a good meal, something
  // sweet, salty or spicy, a hot pot, something cold, a milk tea, cooking a meal.
  NeedLevel indulgence;

  bool operator==(const Needs&) const = default;
};

void to_json(Json& j, const Needs& value);
void from_json(const Json& j, Needs& value);

// Whether the persona smokes, drinks, uses weed, drinks coffee, loves good food, has a sweet tooth,
// a taste for salt or for spice, loves hot pot, loves something cold, loves milk tea or loves to
// cook: `art_metadata.smoking`, `alcoholic`, `drug`, `coffee`, `gluttony`, `sugar`, `salty`,
// `spicy`, `hotpot`, `ice`, `milk_tea`, `cooking`, each nullopt when unset (spec 2026-10-28 §3,
// 2026-11-08 §4, 2026-11-28-dessert-soup-taste-habits-mean-and-drowsy-tones-design.md §5.1,
// 2026-12-06-together-actions-dances-items-habits-and-lucky-color-design.md §5,
// 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §3,
// 2026-12-08-card-v1-6-cooking-treats-and-meal-invitations-design.md §2).
// `diet` (`art_metadata.diet`) is carried with them for the give roll alone: it is not a habit
// (§5.2).
struct Habits {
  std::optional<bool> smoking = std::nullopt;
  std::optional<bool> alcoholic = std::nullopt;
  std::optional<bool> drug = std::nullopt;
  std::optional<bool> coffee = std::nullopt;
  std::optional<bool> gluttony = std::nullopt;
  std::optional<bool> sugar = std::nullopt;
  std::optional<bool> salty = std::nullopt;
  std::optional<bool> spicy = std::nullopt;
  std::optional<bool> hotpot = std::nullopt;
  std::optional<bool> ice = std::nullopt;
  std::optional<bool> milk_tea = std::nullopt;
  std::optional<bool> cooking = std::nullopt;
  // `true` is on a diet.
  std::optional<bool> diet = std::nullopt;

  bool operator==(const Habits&) const = default;

  // How many of the twelve habits are `true`. `diet` is not one.
  [[nodiscard]] std::size_t count_true() const;

  // The key for what `item` is: tobacco, alcohol, weed, coffee, a dish, a dessert, an ice treat or
  // milk tea. nullopt for any other item, or when the key is unset. `salty` and `spicy` are the key
  // of no item; `hotpot` and `cooking` are the keys of the `hotpot_together` and `cook_together`
  // actions, not of an item (`rolls_on_action`).
  [[nodiscard]] std::optional<bool> uses(GivenItem item) const;

  // Whether a give of `item` takes the habit roll: its key is explicitly `false`, or she is on a
  // diet and it is food, a dish, a dessert or an ice treat. A diet decides alone, whatever she
  // craves; soup and every drink pass.
  [[nodiscard]] bool rolls_on(GivenItem item) const;

  // Whether `action` takes the habit roll: a `hotpot_together` when `hotpot` is explicitly `false`
  // or she is on a diet (spec 2026-12-06-together-actions-dances-items-habits-and-lucky-color-
  // design.md §2.2), a `cook_together` the same on `cooking` (spec
  // 2026-12-08-card-v1-6-cooking-treats-and-meal-invitations-design.md §3.3), each whatever
  // `gluttony` says; any other action as a give of what it has her take (`consumed`). `false` for
  // an action that hands her nothing.
  [[nodiscard]] bool rolls_on_action(const UserAction& action) const;
};

// Levels rated `hours` ago, carried forward to now (§3.2).
Needs carried(Needs rated, double hours, Habits habits);

// Hours after the rating at which levels rated `hours` ago next change under `carried`, or nullopt
// when every need is at rest.
std::optional<double> next_change(Needs rated, double hours, Habits habits);

// The levels to store after an accepted give of `item` (spec 2026-10-30 §2.2): the needs the item
// moves are `baseline` (the levels the judge was shown) moved one level, whatever the judge rated
// them; the rest are `judged`, else `baseline`. nullopt when there is nothing to write: no baseline
// and no rating, or an item that moves nothing and no rating.
std::optional<Needs> after_give(std::optional<Needs> baseline, std::optional<Needs> judged,
                                GivenItem item);

} // namespace eros::core
