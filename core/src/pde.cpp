// SPDX-License-Identifier: MIT
#include "eros/core/pde.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/effects.hpp"
#include "eros/core/events.hpp"
#include "eros/core/ghost.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/types.hpp"
#include "pde_internal.hpp"
#include "text_internal.hpp"

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace eros::core {

namespace {

// Decision thresholds: tune here rather than at call sites.
constexpr std::size_t LONG_MSG_CHARS = 30;
constexpr double STALE_HOURS = 24.0;

constexpr double INTRIGUE_LONG_BUMP = 0.02;
constexpr double TENSION_STALE_BUMP = 0.03;

constexpr double ENERGY_COST_PROACTIVE = 0.10;
constexpr double ENERGY_COST_APP_OPEN = 0.0;

constexpr double GHOST_DELTA_TENSION = 0.05;

// Whether `action` is the variant `V`: `matches!(action, UserAction::V { .. })`.
template <class V> bool holds(const UserAction& action) {
  return std::holds_alternative<V>(action.value);
}

// The action of a user message that carries one: `Event::UserMessage { action: Some(a), .. }`.
// nullptr for every other event.
const UserAction* action_of(const Event& event) {
  const auto* message = std::get_if<Event::UserMessage>(&event.value);
  if (message == nullptr || !message->action.has_value()) {
    return nullptr;
  }
  return &*message->action;
}

// How she takes sex without protection (spec 2026-12-07-sex-together-protection-design.md §6): the
// card's `risky` and `is_virgin` folded into one taste. Loving risk raises it and being a virgin
// lowers it, so a persona who is both reads as neutral; disliking risk lowers it as being a virgin
// does, and the two do not add up.
Taste unprotected_taste(const PersonaTraits& persona) {
  switch (persona.risky) {
  case Taste::Love:
    return persona.is_virgin ? Taste::Neutral : Taste::Love;
  case Taste::Neutral:
    return persona.is_virgin ? Taste::Dislike : Taste::Neutral;
  case Taste::Dislike:
    return Taste::Dislike;
  }
  throw std::logic_error("enumerator out of range");
}

// One step down a taste: what a fear (spec
// 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §2.4) does to the taste that
// reads its action, as `is_virgin` does to `risky` for sex without protection.
Taste lowered(Taste taste) {
  switch (taste) {
  case Taste::Love:
    return Taste::Neutral;
  case Taste::Neutral:
  case Taste::Dislike:
    return Taste::Dislike;
  }
  throw std::logic_error("enumerator out of range");
}

// Whether one of the persona's fears covers this action (spec
// 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §2.4): `fear_cold` a ski,
// naked or not; `fear_heat` a sauna, a hot spring (naked or not) and sunbathing. A
// `hotpot_together` is the habit roll's (`refuses_give`).
bool fears(const UserAction& action, const PersonaTraits& persona) {
  if (holds<UserAction::SkiTogether>(action) || holds<UserAction::SkiNakedTogether>(action)) {
    return persona.fear_cold;
  }
  if (holds<UserAction::SaunaTogether>(action) || holds<UserAction::HotSpringTogether>(action) ||
      holds<UserAction::HotSpringNakedTogether>(action) ||
      holds<UserAction::SunbatheTogether>(action)) {
    return persona.fear_heat;
  }
  return false;
}

// What the taste roll reads as her `naturism` (spec
// 2026-12-09-unclothed-world-battle-maidens-and-four-wear-styles-design.md §2.4, §3.2; spec
// 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md §6.2):
// nothing in a world without clothes; `love` for a neutral key in the battle maidens' world and in
// `body_cult`; the key otherwise. Of several worlds, one without clothes comes first, then either
// of those two among them (spec 2026-12-10-card-v1-7-composite-worlds-world-system-follows-the-
// card-and-four-keys-design.md §2.2).
std::optional<Taste> naturism_taste(const PersonaTraits& persona) {
  const Worlds& worlds = persona.setting;
  const bool bare = worlds.contains(Setting::BattleMaidens) || worlds.contains(Setting::BodyCult);
  if (!worlds.has_clothes()) {
    return std::nullopt;
  }
  if (persona.naturism == Taste::Neutral && bare) {
    return Taste::Love;
  }
  return persona.naturism;
}

// The actions a world without clothes has no use for (spec
// 2026-12-09-unclothed-world-battle-maidens-and-four-wear-styles-design.md §2.3): an `ask_wear`, a
// `strip`, an `ask_strip`, a `gift` of clothing.
bool is_about_clothes(const UserAction& action) {
  if (holds<UserAction::AskWear>(action) || holds<UserAction::Strip>(action) ||
      holds<UserAction::AskStrip>(action)) {
    return true;
  }
  const auto* gift = std::get_if<UserAction::Gift>(&action.value);
  return gift != nullptr && gift->kind == ItemKind::Clothing;
}

// The outfit the caller named for this turn, if any (spec
// 2026-10-12-persona-items-and-gift-design.md §6.2).
std::optional<std::string> named_outfit(const Event& event) {
  const auto* message = std::get_if<Event::UserMessage>(&event.value);
  if (message == nullptr) {
    return std::nullopt;
  }
  return message->outfit;
}

// Predict affinity delta sign based on user message length / signals. Conservative: small
// positive/negative heuristics only. Full evaluation remains deterministic so no LLM JSON parsing
// is needed here. As of 4.0 patience is judge-owned and derived (`refresh_endpoints`), so no rule
// delta touches it: the stale rule is absorbed by the endpoint time decay, and the message-length
// nudges were noise-level.
AffinityDeltas predict_reply_deltas(const DecisionInput& input) {
  AffinityDeltas d;

  if (const auto* message = std::get_if<Event::UserMessage>(&input.event.value)) {
    std::size_t chars = 0;
    for (std::size_t at = 0; at < message->content.size();) {
      at += detail::decode(message->content, at).second;
      ++chars;
    }
    // Long, thoughtful user message: small intrigue bump
    if (chars >= LONG_MSG_CHARS) {
      d.intrigue += INTRIGUE_LONG_BUMP;
    }
  }

  // Time gap large: tension bump
  if (input.signals.hours_since_last_message > STALE_HOURS) {
    d.tension += TENSION_STALE_BUMP;
  }

  return d;
}

AffinityDeltas ghost_affinity_deltas() { return AffinityDeltas{.tension = GHOST_DELTA_TENSION}; }

} // namespace

std::optional<ActionResponse> settle_action_response(const Event& event,
                                                     std::optional<ActionResponse> judged) {
  if (action_of(event) != nullptr) {
    return judged.value_or(ActionResponse::Accept);
  }
  return std::nullopt;
}

bool refuses_give(const Event& event, const PersonaTraits& persona, double roll) {
  const UserAction* action = action_of(event);
  if (action == nullptr) {
    return false;
  }
  return (persona.habits.rolls_on_action(*action) ||
          (holds<UserAction::HotpotTogether>(*action) && persona.fear_heat) ||
          ((holds<UserAction::AskTreatMeal>(*action) ||
            holds<UserAction::AskTreatMilkTea>(*action)) &&
           persona.loves_money)) &&
         roll >= UNUSED_SUBSTANCE_ACCEPT;
}

std::optional<Taste> taste_of(const UserAction& action, const PersonaTraits& persona) {
  const auto* give = std::get_if<UserAction::Give>(&action.value);
  const auto* wear = std::get_if<UserAction::AskWear>(&action.value);
  const auto* accessory = std::get_if<UserAction::AskWearAccessory>(&action.value);
  const auto* sex = std::get_if<UserAction::SexTogether>(&action.value);
  const bool jewellery_give =
      give != nullptr && (give->item == GivenItem::Jewelry || give->item == GivenItem::Necklace ||
                          give->item == GivenItem::Gem);
  const bool jewellery_ask = accessory != nullptr && (accessory->accessory == Accessory::Necklace ||
                                                      accessory->accessory == Accessory::Earrings);
  std::optional<Taste> today;
  if (holds<UserAction::AskDancing>(action) || holds<UserAction::DanceTogether>(action)) {
    today = persona.dance;
  } else if (holds<UserAction::Bet>(action)) {
    today = persona.bet == Taste::Neutral ? persona.risky : persona.bet;
  } else if ((holds<UserAction::PlayMahjong>(action) || holds<UserAction::PlayPoker>(action)) &&
             persona.bet != Taste::Neutral) {
    today = persona.bet;
  } else if (holds<UserAction::FightTogether>(action) || holds<UserAction::SparTogether>(action)) {
    today = persona.fighting == Taste::Neutral ? persona.risky : persona.fighting;
  } else if (holds<UserAction::CampTogether>(action)) {
    today = persona.camping;
  } else if (holds<UserAction::SurfTogether>(action) ||
             holds<UserAction::WindsurfTogether>(action) ||
             holds<UserAction::ScubaDiveTogether>(action)) {
    // Spec 2026-12-13-five-accessories-shoes-six-card-keys-two-worlds-windsurf-five-life-events-
    // served-model-and-card-v1-7-3-design.md §6.1–§6.3.
    today = persona.sea_activities == Taste::Neutral ? persona.risky : persona.sea_activities;
  } else if (holds<UserAction::SwimTogether>(action) && persona.water != Taste::Neutral) {
    today = persona.water;
  } else if ((jewellery_give || jewellery_ask) && persona.jewelry != Taste::Neutral) {
    today = persona.jewelry;
  } else if ((holds<UserAction::CommitCrimeTogether>(action) && persona.loves_stealing) ||
             (holds<UserAction::Tip>(action) && persona.loves_money) ||
             (give != nullptr && persona.loves_money && is_valuable(give->item))) {
    today = Taste::Love;
  } else if (sex != nullptr && !sex->protection) {
    today = unprotected_taste(persona);
  } else if (wear != nullptr && wear->style == WearStyle::Underwear) {
    if (persona.underwear == Taste::Neutral) {
      today = naturism_taste(persona);
    } else {
      today = persona.underwear;
    }
  } else if (wear != nullptr && wear->style == WearStyle::Lingerie &&
             persona.underwear != Taste::Neutral) {
    today = persona.underwear;
  } else {
    const std::optional<ActionGroup> kind_group = group(action);
    if (kind_group == ActionGroup::Nude) {
      today = naturism_taste(persona);
    } else if (kind_group == ActionGroup::Thrill) {
      today = persona.risky;
    }
  }
  if (fears(action, persona)) {
    return today.has_value() ? lowered(*today) : Taste::Dislike;
  }
  return today;
}

std::optional<ActionResponse> taste_roll(const Event& event, const PersonaTraits& persona,
                                         double roll) {
  const UserAction* action = action_of(event);
  if (action == nullptr) {
    return std::nullopt;
  }
  const std::optional<Taste> taste = taste_of(*action, persona);
  if (!taste.has_value()) {
    return std::nullopt;
  }
  if (*taste == Taste::Love && roll < LOVER_ACCEPT) {
    return ActionResponse::Accept;
  }
  if (*taste == Taste::Dislike && roll >= UNUSED_SUBSTANCE_ACCEPT) {
    return ActionResponse::Refuse;
  }
  return std::nullopt;
}

bool romance_ruled_out(const Event& event, double chemistry) {
  const auto* message = std::get_if<Event::UserMessage>(&event.value);
  if (message == nullptr || !message->action.has_value()) {
    return false;
  }
  const UserAction& a = *message->action;
  const auto* wear = std::get_if<UserAction::AskWear>(&a.value);
  if (holds<UserAction::Strip>(a) || holds<UserAction::AskStrip>(a) || is_passion(a) ||
      (wear != nullptr && wear->style.has_value() && group(*wear->style) == ActionGroup::Sex)) {
    return !pair_read(message->affinity_scope, chemistry).compatible;
  }
  return false;
}

bool together_ruled_out(const Event& event, bool machine, double chemistry) {
  const auto* message = std::get_if<Event::UserMessage>(&event.value);
  if (message == nullptr || !message->action.has_value()) {
    return false;
  }
  if (holds<UserAction::ToiletTogether>(*message->action)) {
    return machine;
  }
  // The passion group's gate, and its bypass (spec 2026-11-27-passion-group-design.md §4, §5.4).
  const auto* sex = std::get_if<UserAction::SexTogether>(&message->action->value);
  if (sex != nullptr && !sex->ignore_orientation) {
    return !pair_read(message->affinity_scope, chemistry).compatible;
  }
  return false;
}

bool world_ruled_out(const Event& event, const Worlds& setting) {
  const UserAction* action = action_of(event);
  if (action == nullptr) {
    return false;
  }
  const std::optional<EventKind> kind = together_kind(*action);
  if (kind.has_value() && !fits(*kind, setting)) {
    return true;
  }
  if (!setting.has_clothes() && is_about_clothes(*action)) {
    return true;
  }
  if (holds<UserAction::ToiletTogether>(*action)) {
    return !setting.has_toilets();
  }
  if (const auto* give = std::get_if<UserAction::Give>(&action->value)) {
    if (give->item == GivenItem::Gun) {
      return !setting.has_firearms();
    }
    if (give->item == GivenItem::Knife) {
      return !setting.has_weapons();
    }
    return false;
  }
  if (const auto* wear = std::get_if<UserAction::AskWear>(&action->value);
      wear != nullptr && wear->style.has_value()) {
    return !setting.wears(*wear->style);
  }
  return false;
}

bool period_refuses(const Event& event, bool on_period, double roll) {
  if (on_period && roll >= PERIOD_ACCEPT) {
    const UserAction* a = action_of(event);
    if (a != nullptr) {
      const std::optional<EventKind> kind = together_kind(*a);
      return holds<UserAction::SexTogether>(*a) || (kind.has_value() && is_wet(*kind));
    }
  }
  return false;
}

bool status_ruled_out(const Event& event, RelationshipStatus status, bool genome) {
  const UserAction* action = action_of(event);
  if (action == nullptr) {
    return false;
  }
  if (holds<UserAction::Propose>(*action)) {
    return genome && !asked_from(StatusAsk::Propose, status);
  }
  if (holds<UserAction::BreakUp>(*action)) {
    return !genome || !is_breakable(status);
  }
  return false;
}

bool date_ruled_out(const Event& event, std::uint8_t bond_tier, bool offline_now) {
  const UserAction* action = action_of(event);
  if (action == nullptr) {
    return false;
  }
  const auto* date = std::get_if<UserAction::Date>(&action->value);
  if (date == nullptr) {
    return false;
  }
  return offline_now || (date->duration == DateDuration::Mid && bond_tier < 2);
}

ActionPlan decide(const DecisionInput& input) {
  // 0. A user action: always reply, never ghost: the persona answers an action, and with no judge
  //    to decide, it accepts (spec 2026-10-05 §4.3–4.4).
  if (action_of(input.event) != nullptr) {
    return ActionPlan{
        .action_type = ActionType::ReplyText,
        .reply_style = ReplyStyle::Neutral,
        .affinity_deltas = predict_reply_deltas(input),
        .energy_cost = ENERGY_COST_REPLY,
        .context_hints = {},
        .reply_mode = std::nullopt,
        .nudges = TurnNudges(),
        .clothing = named_outfit(input.event),
        .image_caption = std::nullopt,
        .image_ref = ImageRef::Face,
        .aspect_ratio = std::nullopt,
        .action_response = ActionResponse::Accept,
        .refusal_free = false,
    };
  }

  // 1. Ghost judgement (via existing ghost module)
  const GhostSignals ghost_signals{
      .message_count = input.signals.message_count,
      .hours_since_last_ghost = input.signals.hours_since_last_ghost,
  };
  if (decide(input.affinity, ghost_signals) == GhostDecision::Ghost) {
    return ActionPlan{
        .action_type = ActionType::Ghost,
        .reply_style = ReplyStyle::Cold,
        .affinity_deltas = ghost_affinity_deltas(),
        .energy_cost = ENERGY_COST_GHOST,
        .context_hints = {},
        .reply_mode = std::nullopt,
        .nudges = TurnNudges(),
        .clothing = std::nullopt,
        .image_caption = std::nullopt,
        .image_ref = ImageRef::Face,
        .aspect_ratio = std::nullopt,
        .action_response = std::nullopt,
        .refusal_free = false,
    };
  }

  // 2. Proactive trigger is passed through: Phase 6 defines full behaviour
  if (std::holds_alternative<Event::ProactiveTrigger>(input.event.value)) {
    return ActionPlan{
        .action_type = ActionType::Proactive,
        .reply_style = ReplyStyle::Neutral,
        .affinity_deltas = AffinityDeltas(),
        .energy_cost = ENERGY_COST_PROACTIVE,
        .context_hints = {},
        .reply_mode = std::nullopt,
        .nudges = TurnNudges(),
        .clothing = std::nullopt,
        .image_caption = std::nullopt,
        .image_ref = ImageRef::Face,
        .aspect_ratio = std::nullopt,
        .action_response = std::nullopt,
        .refusal_free = false,
    };
  }

  // 3. AppOpen: user just opened the app: route to Proactive path with no cost.
  // Handler / post-process decide whether to actually send anything.
  if (std::holds_alternative<Event::AppOpen>(input.event.value)) {
    return ActionPlan{
        .action_type = ActionType::Proactive,
        .reply_style = ReplyStyle::Neutral,
        .affinity_deltas = AffinityDeltas(),
        .energy_cost = ENERGY_COST_APP_OPEN,
        .context_hints = {},
        .reply_mode = std::nullopt,
        .nudges = TurnNudges(),
        .clothing = std::nullopt,
        .image_caption = std::nullopt,
        .image_ref = ImageRef::Face,
        .aspect_ratio = std::nullopt,
        .action_response = std::nullopt,
        .refusal_free = false,
    };
  }

  // 4. Regular reply
  return ActionPlan{
      .action_type = ActionType::ReplyText,
      .reply_style = ReplyStyle::Neutral,
      .affinity_deltas = predict_reply_deltas(input),
      .energy_cost = ENERGY_COST_REPLY,
      .context_hints = {},
      .reply_mode = std::nullopt,
      .nudges = TurnNudges(),
      .clothing = named_outfit(input.event),
      .image_caption = std::nullopt,
      .image_ref = ImageRef::Face,
      .aspect_ratio = std::nullopt,
      .action_response = std::nullopt,
      .refusal_free = false,
  };
}

ActionPlan plan_for(const DecisionInput& input, ActionType action, std::vector<std::string> hints,
                    std::optional<ReplyMode> reply_mode, std::optional<std::string> clothing,
                    ImageRef image_ref, std::optional<std::string> aspect_ratio,
                    std::optional<ActionResponse> action_response) {
  switch (action) {
  case ActionType::ReplyText:
  case ActionType::ReplyImage:
  case ActionType::ReplyTextImage: {
    // A named outfit wins; a bare image turn keeps it, since the composer dresses the picture
    // with it.
    std::optional<std::string> worn = named_outfit(input.event);
    if (!worn.has_value()) {
      worn = std::move(clothing);
    }
    return ActionPlan{
        .action_type = action,
        .reply_style = ReplyStyle::Neutral,
        .affinity_deltas = predict_reply_deltas(input),
        .energy_cost = ENERGY_COST_REPLY,
        .context_hints = std::move(hints),
        // Mode only makes sense where there is text to deliver; a bare image turn drops it
        // (clothing, unlike mode, is kept: the picture wears it).
        .reply_mode = action == ActionType::ReplyImage ? std::nullopt : reply_mode,
        .nudges = TurnNudges(),
        .clothing = std::move(worn),
        .image_caption = std::nullopt,
        .image_ref = image_ref,
        .aspect_ratio = std::move(aspect_ratio),
        .action_response = settle_action_response(input.event, action_response),
        .refusal_free = false,
    };
  }
  case ActionType::Ghost:
    return ActionPlan{
        .action_type = ActionType::Ghost,
        .reply_style = ReplyStyle::Cold,
        .affinity_deltas = ghost_affinity_deltas(),
        .energy_cost = ENERGY_COST_GHOST,
        .context_hints = {},
        .reply_mode = std::nullopt,
        .nudges = TurnNudges(),
        .clothing = std::nullopt,
        .image_caption = std::nullopt,
        .image_ref = ImageRef::Face,
        .aspect_ratio = std::nullopt,
        .action_response = std::nullopt,
        .refusal_free = false,
    };
  case ActionType::ProductQa:
    return ActionPlan{
        .action_type = ActionType::ProductQa,
        .reply_style = ReplyStyle::Neutral,
        // Out-of-character aside: no relationship movement, no energy, no persona-prompt inputs
        // (hints/mode are dropped: there is no companion prompt to fold them into).
        .affinity_deltas = AffinityDeltas(),
        .energy_cost = 0.0,
        .context_hints = {},
        .reply_mode = std::nullopt,
        .nudges = TurnNudges(),
        .clothing = std::nullopt,
        .image_caption = std::nullopt,
        .image_ref = ImageRef::Face,
        .aspect_ratio = std::nullopt,
        .action_response = std::nullopt,
        .refusal_free = false,
    };
  case ActionType::Proactive:
    throw std::logic_error(
        "plan_for is never called with Proactive; it comes only from pde::decide");
  }
  throw std::logic_error("enumerator out of range");
}

} // namespace eros::core
