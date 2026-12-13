// SPDX-License-Identifier: MIT
#pragma once

// The items of `types` that name another module: the events, affinity, persona, relationship and
// scope types. Everything else is in types_fwd.hpp, which this header includes.

#include "eros/core/affinity.hpp"
#include "eros/core/affinity_fwd.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"

#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace eros::core {

namespace detail {

// The fields of `Event::UserMessage`. The struct sits at namespace scope because clang with
// libstdc++ takes a nested struct that has default member initialisers for not default
// constructible while its enclosing class is open, and so `Event`'s variant of it too.
struct UserMessage {
  std::string content;
  Uuid message_id;
  // Optional caller-supplied prompt traits. Empty for clients that don't send the field.
  std::vector<PromptTrait> prompt_traits;
  // Optional caller-supplied OpenRouter audit passthrough; its content is never inspected.
  std::optional<LlmAudit> audit = std::nullopt;
  // Optional caller-supplied tier (downstream-defined, e.g. "free" / "gold"). Routed opaquely
  // to `model_config.resolve` to pick the per-tier model and allow_traits.
  std::optional<std::string> tier = std::nullopt;
  // Optional caller-supplied memory injection scope (#40). Defaults to
  // `neutral_and_relationship` when absent.
  MemoryScope memory_scope = MemoryScope_default();
  // Optional caller-supplied affinity-axis injection scope (#40). Defaults to `bond` when
  // absent.
  AffinityScope affinity_scope = AffinityScope::bond();
  // The message this turn quotes, resolved from the caller's `reply_to_message_id`. nullopt on
  // ordinary turns and when the id did not resolve. Never affects which history rows are
  // injected.
  std::optional<QuotedMessage> quote = std::nullopt;
  // What the user did this turn besides talking. nullopt on ordinary turns.
  std::optional<UserAction> action = std::nullopt;
  // The outfit the caller named for this turn (spec 2026-10-12-persona-items-and-gift-design.md
  // §6). nullopt means the judge picks.
  std::optional<std::string> outfit = std::nullopt;
  // The user's `fkk` on this turn's together action, as validated (spec
  // 2026-12-05-fkk-and-thrill-moves-design.md §5). False on every turn without it.
  bool fkk = false;
};

} // namespace detail

// Events that drive the engine pipeline. Externally tagged: `{"UserMessage": {...}}`,
// `"ProactiveTrigger"` or `"AppOpen"`.
struct Event {
  using UserMessage = detail::UserMessage;
  struct ProactiveTrigger {};
  struct AppOpen {};

  std::variant<UserMessage, ProactiveTrigger, AppOpen> value;
};

void to_json(Json& j, const Event& value);
void from_json(const Json& j, Event& value);

// Whether her reply to this action is written in the `emotional` tone, accepted or refused, when
// the deployment has the tone on (spec 2026-11-12-emotional-action-replies-design.md §2): every
// naturism and passion together action (spec 2026-11-27-together-action-groups-design.md §5.1;
// spec 2026-11-27-passion-group-design.md §4) and the gestures and status asks below, and an
// `ask_wear` of the naturism or passion group (spec 2026-12-01-ask-wear-design.md §5).
bool speaks_emotionally(const UserAction& self);

// The group of the kind this together action places (spec 2026-11-27 §4.1); nullopt for every
// other action, an `ask_wear` included: it places no kind, so the `erotic` fixed moment, which
// reads this, takes no accepted passion-group outfit for one (spec 2026-12-01-ask-wear-design.md
// §5). The rules that read an action's own group read `group`.
std::optional<ActionGroup> together_group(const UserAction& self);

// The group of this action (spec 2026-12-01-ask-wear-design.md §5): the together kind's when it
// places one, an `ask_wear`'s style's (general without a style); nullopt for every other action.
std::optional<ActionGroup> group(const UserAction& self);

// The status ask this action puts to her (spec 2026-11-23-affinity-50-design.md §8): `propose`
// and `break_up`. nullopt for every other action.
std::optional<StatusAsk> status_ask(const UserAction& self);

// The event an accepted together action puts her in: nullopt for every other action.
std::optional<EventKind> together_kind(const UserAction& self);

// How far the user's `fkk` undresses the pair: for a together action, the kind it places (spec
// 2026-12-05-fkk-and-thrill-moves-design.md §6); for an `ask_wear`, the outfit asked for half
// undressed, never naked, when the pair reads as compatible and the style is not `topless`, which
// is a way of wearing what she has on (spec 2026-12-05-sauna-ladder-and-ask-wear-fkk-design.md
// §7.2), nor `leaf`, which has nothing to undo (spec 2026-12-09-world-classes-six-together-
// actions-leaf-makeup-thunder-design.md §3). nullopt for every other action. `romance_compatible`
// is the pair as `pair_read` reads it.
std::optional<Undress> fkk_undress(const UserAction& self, bool fkk, bool romance_compatible);

// The lines a refusal of this action drops, each one tier (spec
// 2026-11-27-together-action-groups-design.md §5.3). Friendship (`bond`): handing something over,
// giving something to keep, a thrill action, or a jog, a hike, a fishing trip, a bike ride or a
// horse ride, which she may turn down only for not caring for the outdoors. Both lines: the
// naturism counterpart of one of those outdoor five (a streak, a naked hike, a naked ride,
// catching fish naked), and a `sex_together` that names its act (spec
// 2026-11-27-passion-group-design.md §6). An `ask_wear` is turned down on the line of its group:
// bond in the thrill group (`topless`), chemistry otherwise (spec 2026-12-01-ask-wear-design.md
// §5). Romance (`chemistry`): every other physical gesture. None: a tip (spec 2026-10-11 §6),
// seeing through a bluff, a threat or a trick (spec 2026-11-08 §2.2), turning down a date, a
// proposal, a break-up, a challenge, a bet or a quarrel (spec 2026-12-09-world-classes-six-
// together-actions-leaf-makeup-thunder-design.md §4.2), a game of mahjong or poker or a cooking
// challenge (spec
// 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md §5).
// The span views storage that lives as long as the program.
std::span<const AffinityLine> refusal_lines(const UserAction& self);

// The group of an `ask_wear` of this style (spec 2026-12-01-ask-wear-design.md §4; spec
// 2026-12-04-ask-wear-more-styles-design.md): `underwear`, `towel`, `leaves`, `leaf` and
// `naked_apron` naturism, `lingerie` and `sexy_pajamas` passion, `topless` thrill, every other
// style, `custom` included, general.
ActionGroup group(WearStyle self);

// Whether she keeps this outfit into an event of `kind` instead of the engine dressing her for it
// (spec 2026-12-01-ask-wear-design.md §10): a swimsuit or a towel into any of the five clothed wet
// kinds and into sunbathing, which is dressed as a swim (spec 2026-12-06-together-actions-dances-
// items-habits-and-lucky-color-design.md §2.1), a bathrobe or a yukata into the hot spring and the
// sauna (spec 2026-12-05-sauna-ladder-and-ask-wear-fkk-design.md §6).
bool kept_in(WearStyle self, EventKind kind);

// Output of the PDE.
struct ActionPlan {
  ActionType action_type;
  ReplyStyle reply_style;
  AffinityDeltas affinity_deltas;
  double energy_cost;
  std::vector<std::string> context_hints;
  // Judge-decided reply mode for this turn. Set only on LLM-judge, text-bearing turns (reply_text
  // / reply_text_image); nullopt everywhere else (rule PDE, fail-open, tips, ghost, reply_image),
  // and nullopt means the dice own the turn's cadence.
  std::optional<ReplyMode> reply_mode;
  // The dice as rolled at plan finalisation. All-false when a definite reply_mode suppressed the
  // roll, when the action bears no text, or on paths that never roll (proactive, edit turns).
  TurnNudges nudges;
  // What the persona has on this turn: the caller's named outfit when the event carries one, else
  // the judge's (free text, sanitised by the server). Carried on every reply plan, a bare image
  // turn included, since the composer dresses the picture with it; nullopt on ghost, product_qa
  // and proactive plans.
  std::optional<std::string> clothing;
  // What the picture showed, for post-process affinity on image turns. Written by the stream after
  // the composer resolves, so always nullopt at decision time. nullopt also on the `raw` variant
  // and on a failed compose, where the affinity evaluator falls back to a generic photo marker.
  std::optional<std::string> image_caption;
  // Which reference image an image turn builds on (avatar or previous generation). `Face` for
  // non-image actions.
  ImageRef image_ref;
  // Aspect ratio chosen by the PDE for an image turn; nullopt means the caller falls back
  // (request, then config default). Always nullopt for non-image actions.
  std::optional<std::string> aspect_ratio;
  // The response in effect for this turn's user action: set exactly when the event carries an
  // action and the plan replies; nullopt otherwise.
  std::optional<ActionResponse> action_response;
  // A refusal ruled before the judge that drops no line: one her period's roll decided (spec
  // 2026-11-24-period-cycle-design.md §8), which cannot be recomputed from the event after the
  // turn.
  bool refusal_free;
};

// Input bundle consumed by the PDE.
struct DecisionInput {
  Event event;
  Affinity affinity;
  CompanionPersona persona;
  ConversationSignals signals;
};

} // namespace eros::core
