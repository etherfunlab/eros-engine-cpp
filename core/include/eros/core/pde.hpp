// SPDX-License-Identifier: MIT
#pragma once

// Persona Decision Engine: produces an ActionPlan per event.
//
// Strategy: deterministic rules first, LLM fallback only when rules cannot decide. Ghost / energy
// mappings are all rule-based.

#include "eros/core/events.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace eros::core {

// The response in effect for this turn's user action: the judge's when it gave one, accept
// otherwise; nullopt on a turn without an action (spec 2026-10-05-chat-user-actions-design.md
// §4.3).
std::optional<ActionResponse> settle_action_response(const Event& event,
                                                     std::optional<ActionResponse> judged);

// How often she still takes something the habit roll is made on (`Habits::rolls_on`), of the times
// she would otherwise take it (spec 2026-10-28-outing-indulgence-needs-and-habits-design.md §3.1,
// 2026-11-08 §4).
inline constexpr double UNUSED_SUBSTANCE_ACCEPT = 1.0 / 3.0;

// Whether the habit roll refuses this turn's give: a `give` the persona's keys roll on
// (`Habits::rolls_on`: an item whose habit key is explicitly `false`, or food, a dish, a dessert or
// an ice treat while she is on a diet), with `roll` (uniform in [0, 1)) at or above
// `UNUSED_SUBSTANCE_ACCEPT`. Rolled before the judge, so the judge can be told. A `smoke_together`,
// `smoke_weed_together` or `drink_together` is rolled as a give of its item is (spec
// 2026-11-23-twelve-together-actions-and-propose-design.md §5); a `hotpot_together` on `hotpot` and
// `diet` (`Habits::rolls_on_action`), and on `fear_heat` as one more reason for the same roll (spec
// 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §2.4). An `ask_treat_meal` or
// `ask_treat_milk_tea` is rolled as a give of what she takes, and on `loves_money` as one more
// reason (spec 2026-12-08-card-v1-6-cooking-treats-and-meal-invitations-design.md §3.2).
bool refuses_give(const Event& event, const PersonaTraits& persona, double roll);

// How often a persona who loves what an action is takes it before the judge is asked (spec
// 2026-11-28-dance-styles-design.md §7).
inline constexpr double LOVER_ACCEPT = 2.0 / 3.0;

// The taste roll (spec 2026-11-28-dance-styles-design.md §7), made before the judge on an action
// one of the persona's taste keys reads (`taste_of`): a persona who loves it accepts when `roll`
// (uniform in [0, 1)) is below `LOVER_ACCEPT`; one who dislikes it refuses as the habit roll does,
// when `roll` is at or above `UNUSED_SUBSTANCE_ACCEPT`. nullopt leaves the turn to the judge: the
// rest of each roll, a neutral key, and every other action. A `sex_together` without protection is
// rolled on `risky` and `is_virgin` folded into one taste (spec
// 2026-12-07-sex-together-protection-design.md §6).
std::optional<ActionResponse> taste_roll(const Event& event, const PersonaTraits& persona,
                                         double roll);

// Whether this turn's gesture is ruled out before the judge for romance: a `strip` (spec
// 2026-11-08-strip-and-world-setting-design.md §2.1), an `ask_strip` (spec
// 2026-11-28-ask-strip-design.md §4), a gesture with the passion attribute (spec
// 2026-11-28-dance-massage-and-passion-actions-design.md §6.1) or an `ask_wear` of the passion
// group (spec 2026-12-01-ask-wear-design.md §5) from a pair whose scopes are not
// romance-compatible. Not a roll, and no bypass: such a pair always refuses. The pair is read
// through `pair_read` with its `chemistry` score, so at chemistry tier 5 no pair is ruled out (spec
// 2026-12-05-sauna-ladder-and-ask-wear-fkk-design.md §5).
bool romance_ruled_out(const Event& event, double chemistry);

// Whether this turn's together action is ruled out before the judge: a `toilet_together` when the
// persona is a `machine` (spec 2026-11-23-twelve-together-actions-and-propose-design.md §4.1), and
// a `sex_together` from a pair that is not romance-compatible unless it says `ignore_orientation`
// (spec 2026-11-27-passion-group-design.md §4, §5.4). No naturism action is ruled out for
// compatibility (spec 2026-11-27-together-action-groups-design.md §5.1). The pair is read through
// `pair_read` with its `chemistry` score, as `romance_ruled_out` reads it.
bool together_ruled_out(const Event& event, bool machine, double chemistry);

// Whether this turn's action is one the persona's world does not have, ruled out before the judge
// (spec 2026-11-23-hot-spring-fight-challenge-bet-design.md §4; spec
// 2026-11-24-focused-tone-four-together-actions-and-user-gender-design.md §6): a together action
// whose event does not fit `setting`, so a `fight_together` outside `fantasy` and a
// `cycle_together` in it; and in a world without clothes, an action about clothes (spec
// 2026-12-09-unclothed-world-battle-maidens-and-four-wear-styles-design.md §2.3); and in a world
// without toilets, a `toilet_together` (spec
// 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md §6.2).
// Such a refusal drops no line. Of several worlds, a together action is ruled out when its event
// fits none of them, and one member without clothes or without toilets rules out for them all
// (spec 2026-12-10-card-v1-7-composite-worlds-world-system-follows-the-card-and-four-keys-
// design.md §2.2). So does a member without firearms for a `give` of `gun`, and one without
// weapons for a `give` of `knife` or `gun` (spec 2026-12-10-one-pass-over-the-worlds-the-nature-
// class-world-rules-four-give-items-and-two-life-events-design.md §5.1), and an `ask_wear` of a
// style one member's clothing rule does not leave (`Worlds::wears`; §5.3); an ask without a style
// is left to the judge. A `Setting` converts to the one-world `Worlds` it names.
bool world_ruled_out(const Event& event, const Worlds& setting);

// How often she still goes along with sex or water during her period, of the times it would reach
// the judge (spec 2026-11-24-period-cycle-design.md §8).
inline constexpr double PERIOD_ACCEPT = 1.0 / 3.0;

// Whether her period refuses this turn's action before the judge (spec
// 2026-11-24-period-cycle-design.md §8): a `sex_together`, or a together action whose kind is wet
// (spec 2026-11-27-together-action-groups-design.md §5.2), while `on_period`, with `roll` (uniform
// in [0, 1)) at or above `PERIOD_ACCEPT`. Such a refusal drops no line.
bool period_refuses(const Event& event, bool on_period, double roll);

// Whether this turn's status ask is ruled out before the judge (spec
// 2026-11-23-affinity-50-design.md §6.5, §8): on a genome instance, a `propose` from a status it is
// not put from (only `dating`, `fwb` and `situationship` are); a `break_up` without a breakable
// status, and on a BYOC instance always. A BYOC `propose` goes to the judge as before. Such a
// refusal drops no line.
bool status_ruled_out(const Event& event, RelationshipStatus status, bool genome);

// Whether this turn's `date` is ruled out before the judge (spec
// 2026-11-12-activity-sub-session-design.md): she is out of reach, or the date is a `mid` one and
// the bond is below tier 2. Not a roll: such an invitation is always turned down.
bool date_ruled_out(const Event& event, std::uint8_t bond_tier, bool offline_now);

// Core decision function.
//
// Phase 2: rules only. Phase 6 adds the LLM fallback path.
ActionPlan decide(const DecisionInput& input);

// Build the `ActionPlan` for an LLM-chosen action, reusing the rule heuristic and energy constants
// internally. Per action:
//   ReplyText / ReplyImage / ReplyTextImage -> Neutral, predict_reply_deltas,
//                                              ENERGY_COST_REPLY, context_hints = hints,
//                                              reply_mode kept (ReplyImage drops it); clothing
//                                              kept, a named outfit wins
//   Ghost                                   -> Cold, ghost_affinity_deltas,
//                                              ENERGY_COST_GHOST, hints discarded, mode discarded
//   ProductQa                               -> Neutral, all-zero deltas, zero energy,
//                                              hints/mode dropped (out-of-character aside)
//   action_response is settled on the reply arms (settle_action_response) and nullopt on Ghost /
//   ProductQa
//   Proactive                               -> logic_error (comes only from decide)
ActionPlan plan_for(const DecisionInput& input, ActionType action, std::vector<std::string> hints,
                    std::optional<ReplyMode> reply_mode, std::optional<std::string> clothing,
                    ImageRef image_ref, std::optional<std::string> aspect_ratio,
                    std::optional<ActionResponse> action_response);

} // namespace eros::core
