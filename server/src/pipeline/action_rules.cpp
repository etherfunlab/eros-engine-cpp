// SPDX-License-Identifier: MIT
#include "pipeline/action_rules.hpp"

#include "cancelled.hpp"
#include "log.hpp"
#include "prompt/action.hpp"
#include "prompt/clothing.hpp"
#include "prompt/prompt.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/chat_action.hpp"
#include "eros/store/repo/events.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace eros::server::pipeline {

namespace {

namespace asio = boost::asio;
namespace chat = store::repo::chat;
namespace events = store::repo::events;
using core::ActionResponse;
using core::ActionType;
using core::UserAction;

// Whether `action` is one of `Kinds`.
template <class... Kinds> bool is_any(const UserAction& action) {
  return (std::holds_alternative<Kinds>(action.value) || ...);
}

// The action of a user's message; null on any other event and without one.
const UserAction* action_of(const core::Event& event) {
  const auto* const message = std::get_if<core::Event::UserMessage>(&event.value);
  return message != nullptr && message->action ? &*message->action : nullptr;
}

// What closes the line of an action a rule settled.
std::string_view settled_text(const UserAction& action, ActionResponse decided) {
  if (decided == ActionResponse::Accept) {
    return "，这次你会答应";
  }
  if (is_any<UserAction::Strip>(action)) {
    return "，这次你不会让对方这样做";
  }
  if (is_any<UserAction::AskDancing, UserAction::AskStrip, UserAction::AskWear,
             UserAction::AskWearAccessory, UserAction::Bet, UserAction::PlayMahjong,
             UserAction::PlayPoker, UserAction::Date, UserAction::Propose, UserAction::BreakUp>(
          action) ||
      core::together_kind(action) || core::is_passion(action)) {
    return "，这次你不会答应";
  }
  return "，这次你不会收下";
}

} // namespace

bool is_picture_action(const UserAction& action) {
  return is_any<UserAction::Photo, UserAction::Strip, UserAction::AskStrip, UserAction::AskDancing,
                UserAction::AskWear, UserAction::AskWearAccessory>(action) ||
         core::together_kind(action).has_value();
}

std::optional<ActionType> picture_action(const core::Event& event, const core::ActionPlan& plan,
                                         bool image_executor_available) {
  const UserAction* const action = action_of(event);
  if (action == nullptr) {
    return std::nullopt;
  }
  const bool date = is_any<UserAction::Date>(*action);
  if (!date && !is_picture_action(*action)) {
    return std::nullopt;
  }
  if (!date && plan.action_response == ActionResponse::Accept && image_executor_available) {
    const bool stands =
        plan.action_type == ActionType::ReplyTextImage && plan.image_ref == core::ImageRef::Face;
    return stands ? std::nullopt : std::optional(ActionType::ReplyTextImage);
  }
  return core::promises_image(plan.action_type) ? std::optional(ActionType::ReplyText)
                                                : std::nullopt;
}

void apply_forced_refusal(core::ActionPlan& plan, bool refused) {
  if (refused && plan.action_response) {
    plan.action_response = ActionResponse::Refuse;
  }
}

void apply_forced_accept(core::ActionPlan& plan, bool accepted) {
  if (accepted && plan.action_response) {
    plan.action_response = ActionResponse::Accept;
  }
}

std::optional<core::GivenItem> taken_on_accept(const core::Event& event,
                                               std::optional<ActionResponse> response) {
  const UserAction* const action = action_of(event);
  if (action == nullptr || response != ActionResponse::Accept) {
    return std::nullopt;
  }
  const auto taken = core::consumed(*action);
  return taken ? std::optional(taken->first) : std::nullopt;
}

std::optional<core::EventKind> accepted_together(const std::optional<UserAction>& action,
                                                 std::optional<ActionResponse> response) {
  if (!action || response != ActionResponse::Accept) {
    return std::nullopt;
  }
  return core::together_kind(*action);
}

std::optional<std::string> action_text(const core::DecisionInput& input,
                                       std::optional<ActionResponse> decided) {
  const auto* const message = std::get_if<core::Event::UserMessage>(&input.event.value);
  if (message == nullptr || !message->action) {
    return std::nullopt;
  }
  const UserAction& action = *message->action;
  // The user's `fkk` words the action as asked, for the pair as what the user starts reads it.
  const core::PairRead pair =
      core::pair_read(message->affinity_scope, input.affinity.chemistry_score());
  std::string out =
      prompt::asked_action(action, core::fkk_undress(action, message->fkk, pair.compatible));
  std::optional<prompt::Outcomes> outcomes = prompt::social_outcomes(action);
  if (!outcomes && is_any<UserAction::AskStrip>(action)) {
    outcomes = prompt::ask_strip_outcomes(pair.tier(), prompt::wearer(input.persona));
  }
  if (!outcomes) {
    outcomes = prompt::ask_wear_outcomes(action);
  }
  if (outcomes) {
    out += std::format("（accept：{}；refuse：{}）", outcomes->first, outcomes->second);
  }
  if (decided) {
    out += settled_text(action, *decided);
  }
  return out;
}

asio::awaitable<void> store_action_response(store::Pool pool, ActionAnswer answer) {
  const core::Timestamp now = core::utc_now();
  std::optional<events::NewEvent> place;
  if (const auto kind = accepted_together(answer.action, answer.response);
      kind && !answer.on_date) {
    place = events::NewEvent{
        .instance_id = answer.instance_id,
        .session_id = answer.session_id,
        .event_key =
            std::format("action:{}:{}", answer.user_message_id.to_string(), core::as_str(*kind)),
        .kind = *kind,
        .started_at = now,
        .ends_at = now + core::lasts(*kind, answer.roll),
    };
  }
  std::optional<chat::ActionStatusAsk> status;
  if (answer.relationship && answer.action) {
    if (const auto ask = core::status_ask(*answer.action)) {
      status = chat::ActionStatusAsk{
          .session_id = *answer.relationship,
          .ask = *ask,
          .tuning = answer.tuning,
      };
    }
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto stored = co_await chat::set_action_response(pool, answer.user_message_id,
                                                         answer.response, answer.instance_id,
                                                         answer.timezone, std::move(place), status);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!stored) {
    log::warn(log::kTarget, "stream: action response write failed: " + to_string(stored.error()));
    co_return;
  }
  if (!*stored) {
    co_return;
  }
  const auto ended = co_await events::end_intimate_after_message(
      pool, answer.instance_id, answer.user_message_id, core::utc_now());
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!ended) {
    log::warn(log::kTarget, "stream: ending an intimate event failed: " + to_string(ended.error()));
  }
}

} // namespace eros::server::pipeline
