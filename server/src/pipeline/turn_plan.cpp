// SPDX-License-Identifier: MIT
#include "pipeline/turn_plan.hpp"

#include "log.hpp"
#include "pipeline/action_rules.hpp"
#include "pipeline/fail_open.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/inner_state.hpp"
#include "pipeline/judge.hpp"
#include "pipeline/turn_context.hpp"
#include "pipeline/turn_rules.hpp"
#include "pipeline/turn_tone.hpp"
#include "prompt/clothing.hpp"
#include "prompt/prompt.hpp"
#include "rng.hpp"
#include "task.hpp"
#include "uuid_v4.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/pde.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/tone.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/decision.hpp"
#include "eros/store/repo/events.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <format>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::pipeline {

namespace {

namespace asio = boost::asio;
namespace chat = store::repo::chat;
namespace decision = store::repo::decision;
using core::ActionResponse;
using core::ActionType;
using log::kTarget;

std::optional<core::EventKind>
kind_of(const std::optional<store::repo::events::EventRecord>& event) {
  return event ? std::optional{event->kind} : std::nullopt;
}

// The judge is the first model to see the message, so this is the moment the user's row was read.
asio::awaitable<void> mark_read(store::Pool pool, core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto marked = co_await chat::mark_user_message_consumed(pool, user_message_id);
  if (!marked) {
    log::warn(kTarget, std::format("stream: read receipt for {} failed: {}",
                                   user_message_id.to_string(), store::to_string(marked.error())));
  }
}

asio::awaitable<void> record_decision(store::Pool pool, decision::DecisionEventInsert row) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto written = co_await decision::record(pool, std::move(row));
  if (!written) {
    log::warn(kTarget, std::format("pde: decision-event audit write failed: {}",
                                   store::to_string(written.error())));
  }
}

// The plan of the judge's verdict. `hints` is its `inner_state`, cleaned.
core::ActionPlan plan_of(const TurnContext& turn, const JudgeInputs& ask, const PdeVerdict& verdict,
                         std::vector<std::string> hints) {
  const ActionType action =
      guard_action(verdict.action, turn.input.affinity, turn.input.signals, ask.image_executor,
                   ask.product_qa_recent.has_value(), turn.message.action.has_value());
  // With the wardrobe steward on, what she wears is the steward's to say.
  std::optional<std::string> clothing;
  if (verdict.clothing && !turn.state.model_config->wardrobe_enabled()) {
    if (std::string line = sanitize_inner_state(*verdict.clothing); !line.empty()) {
      clothing = std::move(line);
    }
  }
  const bool picture = action == ActionType::ReplyImage || action == ActionType::ReplyTextImage;
  return core::plan_for(turn.input, action, std::move(hints), verdict.reply_mode,
                        std::move(clothing), picture ? verdict.image_ref : core::ImageRef::Face,
                        picture ? verdict.aspect_ratio : std::nullopt, verdict.action_response);
}

// `plan` again with another `action`: a picture of her face, in `aspect`.
core::ActionPlan replanned(const TurnContext& turn, core::ActionPlan plan, ActionType action,
                           std::optional<std::string> aspect) {
  return core::plan_for(turn.input, action, std::move(plan.context_hints), plan.reply_mode,
                        std::move(plan.clothing), core::ImageRef::Face, std::move(aspect),
                        plan.action_response);
}

// What the rules, the action and the caller's own ask for a picture make of the plan.
core::ActionPlan settled_plan(const TurnContext& turn, const TurnRules& rules, bool image_executor,
                              core::ActionPlan plan) {
  apply_forced_refusal(plan, rules.decided == ActionResponse::Refuse);
  apply_forced_accept(plan, rules.decided == ActionResponse::Accept);

  if (const auto action = picture_action(turn.input.event, plan, image_executor)) {
    const bool was_picture = plan.action_type == ActionType::ReplyImage ||
                             plan.action_type == ActionType::ReplyTextImage;
    std::optional<std::string> aspect;
    if (*action == ActionType::ReplyTextImage && was_picture) {
      aspect = plan.aspect_ratio;
    }
    plan = replanned(turn, std::move(plan), *action, std::move(aspect));
  }
  const std::optional<core::UserAction>& action = turn.message.action;
  // A date turn never has a picture.
  const bool date_turn = action && std::holds_alternative<core::UserAction::Date>(action->value);
  if (turn.message.force_image() && !date_turn) {
    plan = replanned(turn, std::move(plan), ActionType::ReplyImage, std::nullopt);
  }

  // `plan_for` leaves this out of the plans it makes.
  plan.refusal_free = rules.period_refused;
  // An accepted strip undresses her whatever outfit was named, which `plan_for` would put back.
  if (action && plan.action_response == ActionResponse::Accept) {
    if (std::holds_alternative<core::UserAction::Strip>(action->value)) {
      plan.clothing = prompt::stripped_clothing(turn.message.outfit);
    } else if (std::holds_alternative<core::UserAction::AskStrip>(action->value)) {
      plan.clothing = prompt::self_stripped_clothing(
          turn.pair.tier(), prompt::wearer(turn.input.persona), turn.message.outfit);
    }
  }
  return plan;
}

// The tone of the turn's reply. She is asked whether she just woke only on a turn that could roll
// `drowsy`; the five rolls are drawn on every turn.
asio::awaitable<std::optional<core::Tone>> draw_tone(Turn turn, ActionType planned,
                                                     std::optional<ActionResponse> response,
                                                     std::optional<core::Needs> needs, Rng* rng) {
  const llm::model_config::ModelConfig& config = *turn->state.model_config;
  const core::Affinity& affinity = turn->input.affinity;
  const std::optional<core::UserAction>& action = turn->message.action;
  const std::optional<core::EventKind> foreground = kind_of(turn->current.foreground);
  const bool text = core::bears_text(planned);
  const bool compatible = core::romance_compatible(turn->message.affinity_scope);
  const bool cold_war = affinity.relationship.cold_war();

  ToneChances chances;
  const double base = config.tone_emotional_probability();
  if (base > 0.0 && text) {
    if (action) {
      chances.listed_emotional = core::speaks_emotionally(*action);
    } else {
      chances.emotional = core::emotional_probability(
          base, prompt::persona_moody(turn->input.persona), needs ? &*needs : nullptr, compatible);
    }
  }
  const core::EroticGate gate{
      .key = config.tone_erotic_probability(),
      .compatible = compatible,
      .cold_war = cold_war,
      .is_virgin = turn->traits.is_virgin,
      .chem_tier = affinity.chem_tier(),
  };
  if (text && !action) {
    chances.focused = core::focused_probability(config.tone_focused_probability(),
                                                kind_of(turn->current.background), foreground,
                                                turn->traits.employed);
    chances.erotic = core::everyday_erotic_probability(gate, turn->traits.sex_addict, foreground);
    chances.mean = core::mean_probability(config.tone_mean_probability(), cold_war);
    const double drowsy = config.tone_drowsy_probability();
    if (drowsy > 0.0 && !foreground) {
      // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
      // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
      const bool just_woke = co_await read_or(
          store::repo::events::just_woke(turn->state.pool, turn->message.session_id,
                                         turn->message.instance_id, turn->current.at),
          "just-woke read");
      chances.drowsy = core::drowsy_probability(drowsy, just_woke, std::nullopt);
    }
  } else if (text && response == ActionResponse::Accept &&
             (core::together_group(*action) == core::ActionGroup::Sex ||
              core::is_passion(*action))) {
    chances.erotic = core::fixed_erotic_probability(gate);
  }

  ToneRolls rolls{};
  for (double& roll : rolls) {
    roll = gen_f64(*rng);
  }
  co_return decide_tone(chances, rolls);
}

} // namespace

asio::awaitable<TurnDecision> decide_turn(Turn turn, TurnRules rules, JudgeInputs ask,
                                          FrameSink sink, Rng* rng) {
  const AppState& state = turn->state;
  const PersistedUserMessage& message = turn->message;
  const core::DecisionInput& input = turn->input;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const asio::any_io_executor executor = co_await asio::this_coro::executor;

  std::optional<PdeDecisionRun> run;
  if (ask.pde) {
    std::string ctx = build_pde_ctx(ask.transcript, input,
                                    {
                                        .image_available = ask.image_executor,
                                        .product_qa_recent = ask.product_qa_recent,
                                        .body_state = ask.body_state,
                                        .needs = turn->prior_needs,
                                        .event = ask.event,
                                        .decided = rules.decided,
                                    });
    spawn(executor, mark_read(state.pool, message.user_message_id));
    run = co_await run_pde_decision(state, message.session_id, *ask.pde, std::move(ctx),
                                    [&sink](std::string piece) {
                                      sink(ProtocolFrame::Reasoning{.content = std::move(piece)});
                                    });
  }

  std::vector<std::string> hints;
  std::optional<core::ActionPlan> judged;
  std::optional<core::Needs> rated;
  if (run && run->verdict) {
    const PdeVerdict& verdict = *run->verdict;
    if (std::string line = sanitize_inner_state(verdict.inner_state); !line.empty()) {
      hints.push_back(std::move(line));
    }
    judged = plan_of(*turn, ask, verdict, hints);
    if (verdict.needs) {
      rated = verdict.needs->resolve(turn->prior_needs);
    }
  }
  core::ActionPlan plan =
      settled_plan(*turn, rules, ask.image_executor,
                   apply_ghosting_killswitch(judged ? std::move(*judged) : core::decide(input),
                                             turn->ghosting, input, std::move(hints)));

  // The rating is of her and not of the reply, so it is stored whatever becomes of the turn. What
  // she took on an accepted action moves it.
  const auto taken = taken_on_accept(input.event, plan.action_response);
  const std::optional<core::Needs> written =
      taken ? core::after_give(turn->prior_needs, rated, *taken) : rated;
  if (written) {
    co_await write_or_warn(chat::set_needs(state.pool, message.user_message_id, *written),
                           "needs write");
  }
  TurnDecision out{
      .plan = std::move(plan),
      .needs = written ? written : turn->prior_needs,
      .needs_text = std::nullopt,
      .tone = std::nullopt,
      .failures = {},
  };
  if (out.needs) {
    out.needs_text =
        prompt::needs_line(*out.needs, prompt::persona_habits(input.persona), gen_f64(*rng));
  }

  out.tone =
      co_await draw_tone(turn, out.plan.action_type, out.plan.action_response, out.needs, rng);
  // An action already says what the turn is about, the emotional template has no `[this_turn]`, and
  // the focused one holds a line of its own there.
  const bool rolls_nudges =
      !out.plan.reply_mode && core::bears_text(out.plan.action_type) && !message.action &&
      !(out.tone &&
        (core::on_emotional_template(*out.tone) || core::on_focused_template(*out.tone)));
  if (rolls_nudges) {
    out.plan.nudges = prompt::roll_nudges(&input.affinity, message.affinity_scope, *rng);
  }

  if (run) {
    const SplitFailures split = split_failures(run->failures);
    decision::DecisionEventInsert row{
        .run_id = new_v4(),
        .user_id = message.user_id,
        .session_id = message.session_id,
        .message_id = message.user_message_id,
        .status = std::string(as_str(run->status)),
        .action = std::string(action_type_audit_str(out.plan.action_type)),
        .payload = pde_audit_payload(*run, out.plan.reply_mode,
                                     rolls_nudges ? std::optional{out.plan.nudges} : std::nullopt),
        .inputs = pde_inputs_snapshot(input.affinity, turn->prior_needs),
        .generation_id = run->generation_id,
        .llm_attempts = column_of(split.llm_attempts),
        .gateway_errors = column_of(split.gateway_errors),
    };
    if (run->verdict) {
      row.proposed_action = std::string(as_str(run->verdict->action));
    }
    spawn(executor, record_decision(state.pool, std::move(row)));
    out.failures = std::move(run->failures);
  }
  co_return out;
}

} // namespace eros::server::pipeline
