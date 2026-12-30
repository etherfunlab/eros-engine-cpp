// SPDX-License-Identifier: MIT
#include "pipeline/reply_facts.hpp"

#include "pipeline/action_rules.hpp"
#include "pipeline/picture_state.hpp"
#include "pipeline/scene.hpp"
#include "pipeline/turn.hpp"
#include "pipeline/turn_context.hpp"
#include "pipeline/wardrobe.hpp"
#include "prompt/clothing.hpp"
#include "prompt/prompt.hpp"
#include "rng.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/store/repo/events.hpp"
#include "eros/store/repo/image_events.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace eros::server::pipeline {

namespace {

namespace asio = boost::asio;
using core::ActionResponse;
using core::EventKind;
using core::WearStyle;

// The outfit of an accepted `ask_wear`: `topless` goes over her last picture, and a swimsuit is
// her sex history's to pick. None on any other turn.
asio::awaitable<std::optional<wardrobe::AskedWear>>
asked_outfit(Turn turn, std::optional<ActionResponse> response, Rng* rng) {
  const PersistedUserMessage& message = turn->message;
  if (!message.action || response != ActionResponse::Accept) {
    co_return std::nullopt;
  }
  const auto ask = core::wear(*message.action);
  if (!ask) {
    co_return std::nullopt;
  }
  const auto& [style, name] = *ask;
  std::optional<store::repo::image_events::LastWorn> last;
  if (style == WearStyle::Topless) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    last = co_await wardrobe::last_worn(turn->state.pool, message.instance_id,
                                        message.user_message_id, core::utc_now());
  }
  auto water = prompt::WaterWear::of(turn->input.persona, turn->pair, *rng);
  if (style == WearStyle::Swimsuit && water.could_be_virgin()) {
    water = co_await narrow_virginity(turn->state.pool, message.instance_id, water, std::nullopt);
  }
  co_return wardrobe::asked_wear(style, name, water, last ? &*last : nullptr);
}

// What the engine itself dresses her in: the line, the `wear` of an outfit she keeps into the
// water, and how far the `fkk` undresses her over it.
struct EngineDress {
  std::optional<std::string> clothing;
  std::optional<std::string> inherited;
  std::optional<core::Undress> undress;
};

struct DressAsk {
  std::optional<ActionResponse> response;
  PlacedAct act;
  std::optional<EventKind> foreground;
  std::optional<core::Undress> undress;
  std::optional<wardrobe::AskedWear> asked;
  std::optional<prompt::Intimacy> intimacy;
};

// A world without clothes comes first, then the outfit she was asked into, then the passion act,
// then the water she is in or her nakedness. One who fears the cold keeps a coat over a naked line
// of the last two until she takes it off for the user.
asio::awaitable<EngineDress> engine_dress(Turn turn, DressAsk ask, Rng* rng) {
  const PersistedUserMessage& message = turn->message;
  const auto& pool = turn->state.pool;
  const auto& current = turn->current;
  const core::CompanionPersona& persona = turn->input.persona;
  if (auto nothing = prompt::world_clothing(persona)) {
    co_return EngineDress{.clothing = std::move(nothing), .inherited = {}, .undress = {}};
  }
  if (ask.asked) {
    std::optional<std::string> clothing = std::move(ask.asked->engine);
    if (!clothing && !turn->state.model_config->wardrobe_enabled()) {
      clothing = std::move(ask.asked->fallback);
    }
    co_return EngineDress{
        .clothing = std::move(clothing),
        .inherited = {},
        .undress = ask.act.undress,
    };
  }

  // When the foreground began: now, when this turn places it.
  std::optional<core::Timestamp> began;
  if (ask.act.kind && core::slot(*ask.act.kind) == core::Slot::Foreground) {
    began = current.at;
  } else if (current.foreground) {
    began = current.foreground->started_at;
  }
  const bool stripped_now =
      ask.response == ActionResponse::Accept && message.action &&
      (std::holds_alternative<core::UserAction::Strip>(message.action->value) ||
       std::holds_alternative<core::UserAction::AskStrip>(message.action->value));
  const auto event_of = [&](EventKind kind) {
    return began ? std::optional{Began{.kind = kind, .at = *began}} : std::nullopt;
  };

  EngineDress out;
  if (ask.intimacy) {
    // No coat goes on over a line the act keeps, but one she was already shown in stays.
    if (ask.intimacy->kept) {
      // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
      // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
      out.clothing = co_await coat_off(pool, message.instance_id, ask.intimacy->her_clothing, began,
                                       current.at, stripped_now);
    } else {
      out.clothing = co_await coat_over(pool, message.instance_id, ask.intimacy->her_clothing,
                                        event_of(EventKind::HavingSexTogether),
                                        turn->traits.fear_cold, current.at, stripped_now);
    }
    co_return out;
  }

  std::optional<core::Uuid> placing;
  if (ask.act.kind) {
    placing = message.user_message_id;
  } else if (current.foreground) {
    placing = current.foreground->message_id;
  }
  const auto wear = prompt::WaterWear::of(persona, turn->pair, *rng);
  auto dress = co_await water_clothing_for(pool, message.instance_id, ask.foreground, placing,
                                           ask.undress, wear);
  std::optional<std::string> line;
  if (dress) {
    line = std::move(dress->clothing);
    out.inherited = std::move(dress->wear);
  }
  std::optional<Began> event;
  if (ask.foreground) {
    event = event_of(*ask.foreground);
  }
  out.clothing = co_await coat_over(pool, message.instance_id, std::move(line), event, wear.cold,
                                    current.at, stripped_now);
  out.undress = ask.undress;
  co_return out;
}

} // namespace

std::optional<prompt::Doing> PlacedAct::doing() const& {
  if (!kind) {
    return std::nullopt;
  }
  return prompt::Doing{.kind = *kind, .text = words, .undress = undress};
}

PlacedAct placed_act(const TurnContext& turn, std::optional<ActionResponse> response) {
  const std::optional<core::UserAction>& action = turn.message.action;
  PlacedAct out{.kind = accepted_together(action, response), .words = {}, .undress = {}};
  if (action) {
    out.words = core::together_text(*action);
    out.undress = core::fkk_undress(*action, turn.message.fkk, turn.pair.compatible);
  }
  return out;
}

asio::awaitable<bool> starts_together(Turn turn, PlacedAct act) {
  if (!act.kind) {
    co_return false;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto held = co_await under_way(turn->state.pool, turn->current, *act.kind);
  co_return starts_event(NamedEvent{.kind = *act.kind, .words = std::move(act.words)}, held);
}

asio::awaitable<turn::TurnFacts> settle_facts(Turn turn, FactsAsk ask, Rng* rng) {
  const PersistedUserMessage& message = turn->message;
  const core::CompanionPersona& persona = turn->input.persona;
  const store::repo::events::CurrentEvents& current = turn->current;
  const bool compatible = turn->pair.compatible;
  const std::optional<prompt::Doing> doing = ask.act.doing();
  const std::optional<prompt::Doing> foreground =
      picture_kinds(current, doing, compatible).foreground;
  const std::optional<EventKind> foreground_kind =
      foreground ? std::optional{foreground->kind} : std::nullopt;

  const auto pair_wear = prompt::WaterWear::of(persona, turn->pair, *rng);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const std::optional<PassionScene> passion = co_await passion_scene(
      turn->state.pool, message.instance_id, current, ask.act.kind,
      TurnAction{.action = message.action, .fkk = message.fkk}, message.user_gender,
      turn::stored_outfit(ask.before, current.at), pair_wear);
  std::optional<prompt::Doing> stored_act;
  if (passion && !ask.act.kind && passion->name) {
    stored_act = prompt::Doing{.kind = EventKind::HavingSexTogether, .text = *passion->name};
  }
  std::optional<wardrobe::AskedWear> asked =
      co_await asked_outfit(turn, ask.plan.action_response, rng);
  // The picture reads her state over her clothing, so on a turn she changes into what she was asked
  // to wear it does not say how undressed the event left her.
  store::repo::events::CurrentEvents pictured = current;
  if (asked && pictured.foreground) {
    pictured.foreground->fkk = false;
  }
  std::optional<std::string> state =
      picture_state_of(pictured, doing ? doing : stored_act, compatible);

  DressAsk dress_ask{
      .response = ask.plan.action_response,
      .act = ask.act,
      .foreground = foreground_kind,
      .undress = shown_undress(foreground, turn->traits.decorum),
      .asked = asked,
      .intimacy = std::nullopt,
  };
  if (passion) {
    dress_ask.intimacy = passion->intimacy;
  }
  EngineDress dress = co_await engine_dress(turn, std::move(dress_ask), rng);

  prompt::EventLines lines = std::move(ask.event_lines);
  lines.under_way =
      prompt::events_reply_text_starting(current, doing, compatible, prompt::music_taste(persona));
  const bool answered = ask.scene.has_value();
  if (ask.scene) {
    auto& line = ask.scene->when == scene::TurnScene::When::Here ? lines.scene : lines.last_scene;
    line = std::move(ask.scene->place);
  }
  turn::TurnFacts facts{
      .now = prompt::NowContext::for_user(message.user_locale, core::utc_now()),
      .driving_message = message.user_message_id,
      .before = std::move(ask.before),
      .event_lines = std::move(lines),
      .starts_event = ask.starts,
      .doing = std::move(state),
      .body_state = std::move(ask.body_state),
      .needs = std::move(ask.needs),
      .partner_gender = partner_gender_of(current, ask.act.kind, message.user_gender),
      .engine_clothing = std::move(dress.clothing),
      .inherited = std::move(dress.inherited),
      .asked = std::move(asked),
      .user_text = message.content,
      .action = message.action,
      .action_undress = ask.act.undress,
      .action_response = ask.plan.action_response,
      .undress = dress.undress,
      .torn = turn::torn_in_fight(turn->traits.setting, foreground_kind),
  };
  if (passion) {
    facts.intimacy = passion->intimacy.section;
  }
  if (message.action && ask.plan.action_response == ActionResponse::Accept) {
    facts.accessory = core::accessory(*message.action);
  }
  if (ask.directed && !answered) {
    facts.event_lines.last_scene = facts.carried_place();
  }
  co_return facts;
}

} // namespace eros::server::pipeline
