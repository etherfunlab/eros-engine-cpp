// SPDX-License-Identifier: MIT
#include "pipeline/stream.hpp"

#include "app_state.hpp"
#include "byok.hpp"
#include "error.hpp"
#include "log.hpp"
#include "pipeline/activity.hpp"
#include "pipeline/burst.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/handlers.hpp"
#include "pipeline/life_choice.hpp"
#include "pipeline/post_process.hpp"
#include "pipeline/reply_request.hpp"
#include "pipeline/signals.hpp"
#include "pipeline/turn.hpp"
#include "prompt/prompt.hpp"
#include "prompt_log.hpp"
#include "rng.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/effects.hpp"
#include "eros/core/events.hpp"
#include "eros/core/json.hpp"
#include "eros/core/pde.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/byok.hpp"
#include "eros/llm/provider.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/activity.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/events.hpp"
#include "eros/store/repo/scene_state.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <algorithm>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline {

namespace asio = boost::asio;

namespace {

namespace events = store::repo::events;
namespace repo = store::repo;
using core::ActionType;
using log::kTarget;

// What a failed read of the turn reads as, after a warning.
template <class T>
T read_or(std::expected<T, store::Error> read, std::string_view what, T fallback = {}) {
  if (read) {
    return std::move(*read);
  }
  log::warn(kTarget, std::format("stream: {} failed: {}", what, store::to_string(read.error())));
  return fallback;
}

template <class T> const T* pointer(const std::optional<T>& value) {
  return value ? &*value : nullptr;
}

void warn_failed(const std::expected<void, store::Error>& write, std::string_view what) {
  if (!write) {
    log::warn(kTarget, std::format("stream: {} failed: {}", what, store::to_string(write.error())));
  }
}

// A turn met with silence: a message with nothing in it.
void send_ghost(const FrameSink& sink) {
  const std::string id = ulid_string(new_ulid());
  sink(ProtocolFrame::Meta{.message_id = id, .action_type = FrameActionType::Ghost});
  sink(ProtocolFrame::Done{.message_id = id});
}

// `apply_ghosting_killswitch`: with ghosting off, a silence becomes a reply.
core::ActionPlan apply_ghosting_killswitch(core::ActionPlan plan, bool ghosting,
                                           const core::DecisionInput& input) {
  if (ghosting || plan.action_type != ActionType::Ghost) {
    return plan;
  }
  return core::plan_for(input, ActionType::ReplyText, {}, std::nullopt, std::nullopt,
                        core::ImageRef::Face, std::nullopt, std::nullopt);
}

asio::awaitable<std::expected<void, store::Error>> reset_ghost_streak(store::Pool pool,
                                                                      core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  const auto done =
      co_await store::query("UPDATE engine.companion_affinity SET ghost_streak = 0, updated_at = "
                            "now() WHERE session_id = $1 AND ghost_streak <> 0")
          .bind(session_id)
          .execute(**connection);
  if (!done) {
    co_return std::unexpected(done.error());
  }
  co_return std::expected<void, store::Error>{};
}

asio::awaitable<events::CurrentEvents> read_current(store::Pool pool, core::Uuid instance_id,
                                                    core::Uuid user_message_id,
                                                    std::optional<core::Health> period) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto read = co_await events::current(pool, instance_id, user_message_id, core::utc_now(), period);
  if (!read) {
    log::warn(kTarget,
              std::format("stream: event read failed: {}", store::to_string(read.error())));
    co_return events::CurrentEvents::none(core::utc_now());
  }
  co_return std::move(*read);
}

// `刚才`: an offline stretch she has not explained, a separation she is back from, a false alarm
// not yet resolved, and a date just over.
asio::awaitable<std::optional<std::string>> read_just_now(store::Pool pool, core::Uuid session_id,
                                                          core::Uuid instance_id,
                                                          core::Timestamp at,
                                                          std::vector<core::EventKind> offline) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto stretch = read_or(
      co_await events::unexplained_offline(pool, session_id, instance_id, at, std::move(offline)),
      "offline read");
  const auto separation = read_or(
      co_await events::unreturned_separation(pool, session_id, instance_id, at), "separation read");
  const auto scare =
      read_or(co_await events::unresolved_scare(pool, session_id, instance_id, at), "scare read");
  const auto date_back =
      read_or(co_await repo::activity::returned_from(pool, session_id, at), "date return read");
  co_return prompt::just_now_text(pointer(stretch), pointer(separation), pointer(scare),
                                  pointer(date_back));
}

// `scene::before`.
asio::awaitable<repo::scene_state::SceneBefore>
read_scene_before(store::Pool pool, core::Uuid instance_id, core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto read =
      co_await repo::scene_state::before(pool, instance_id, user_message_id, core::utc_now());
  if (!read) {
    log::warn(kTarget, std::format("scene: state read failed instance={} error={}",
                                   instance_id.to_string(), store::to_string(read.error())));
    co_return repo::scene_state::SceneBefore{};
  }
  co_return std::move(*read);
}

// Whether her period turns the turn's action down. Every rule and roll made before the judge is of
// a user action, which this turn has none of; the rolls are drawn all the same.
bool rules_before_judge(const core::DecisionInput& input, const core::PersonaTraits& traits,
                        const events::CurrentEvents& current, bool offline_now, Rng& rng) {
  const core::Event& event = input.event;
  const double chemistry = input.affinity.chemistry_score();
  const bool give_refused = core::refuses_give(event, traits, gen_f64(rng));
  const bool strip_refused = core::romance_ruled_out(event, chemistry);
  const bool together_refused = core::together_ruled_out(event, traits.machine, chemistry);
  const bool world_refused = core::world_ruled_out(event, traits.setting);
  const bool on_period = current.cycle && current.cycle->kind == core::EventKind::Period;
  const bool period_refused = !strip_refused && !together_refused && !world_refused &&
                              core::period_refuses(event, on_period, gen_f64(rng));
  const bool date_refused = core::date_ruled_out(event, input.affinity.bond_tier(), offline_now);
  const bool status_refused = core::status_ruled_out(event, input.affinity.relationship.status,
                                                     input.persona.instance.genome_id.has_value());
  if (!(give_refused || strip_refused || together_refused || world_refused || period_refused ||
        date_refused || status_refused)) {
    // The taste roll settles an action's response; without an action it settles nothing.
    static_cast<void>(core::taste_roll(event, traits, gen_f64(rng)));
  }
  return period_refused;
}

// The engine's clothing line of a turn with nothing in the foreground.
std::optional<std::string> engine_clothing(const core::CompanionPersona& persona,
                                           core::PairRead pair, Rng& rng) {
  // The first coin is the passion act's, drawn whether or not there is one.
  static_cast<void>(prompt::WaterWear::of(persona, pair, rng));
  if (auto nothing = prompt::world_clothing(persona)) {
    return nothing;
  }
  const auto wear = prompt::WaterWear::of(persona, pair, rng);
  const auto line = prompt::water_clothing(std::nullopt, wear);
  return line ? std::optional<std::string>(*line) : std::nullopt;
}

} // namespace

core::Event PersistedUserMessage::to_event() const {
  return {
      .value =
          core::Event::UserMessage{
              .content = content,
              .message_id = user_message_id,
              .prompt_traits = prompt_traits,
              .audit = audit,
              .tier = tier,
              .memory_scope = memory_scope,
              .affinity_scope = affinity_scope,
              .quote = quote,
          },
  };
}

std::optional<ProtocolFrame> body_state_frame(core::Uuid user_message_id,
                                              const std::vector<core::ActiveEffect>& effects) {
  if (effects.empty()) {
    return std::nullopt;
  }
  return ProtocolFrame::BodyState{.user_message_id = user_message_id, .effects = effects};
}

std::optional<ProtocolFrame> action_response_frame(core::Uuid user_message_id,
                                                   const core::Value* metadata) {
  const auto response = prompt::action_response_from_metadata(metadata);
  if (!response) {
    return std::nullopt;
  }
  return ProtocolFrame::ActionResponse{.user_message_id = user_message_id, .response = *response};
}

asio::awaitable<void> run_stream_with(AppState state, TurnInputs in, FrameSink sink, Rng* rng) {
  const PersistedUserMessage& message = in.message;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto turn = co_await activity::turn_session(state.pool, message.session_id);
  if (!turn) {
    const std::string text =
        std::format("turn session read failed: {}", store::to_string(turn.error()));
    log::warn(kTarget, "stream: " + text);
    sink(internal_error(text));
    co_return;
  }
  const bool on_date = turn->activity.has_value();
  auto affinity = co_await repo::affinity::load_or_create(state.pool, turn->relationship,
                                                          message.user_id, message.instance_id);
  if (!affinity) {
    const std::string text =
        std::format("affinity load failed: {}", store::to_string(affinity.error()));
    log::warn(kTarget, "stream: " + text);
    sink(internal_error(text));
    co_return;
  }
  affinity->apply_time_decay();
  affinity->refresh_endpoints(state.config->affinity_tuning);
  const core::ConversationSignals signals = co_await compute_signals_for_session(
      state.pool, message.session_id, *affinity, message.user_message_id);
  const core::DecisionInput input{
      .event = message.to_event(),
      .affinity = *affinity,
      .persona = std::move(in.persona),
      .signals = signals,
  };
  const core::PairRead pair =
      core::pair_read(message.affinity_scope, input.affinity.chemistry_score());

  const std::vector<core::ActiveEffect> given_effects = read_or(
      co_await handlers::load_effects(state.pool, turn->relationship, message.user_message_id),
      "lingering effects read");
  if (!message.has_action && !on_date) {
    const auto converted = co_await life_choice::convert_ignored_ask(
        state, message.session_id, message.instance_id, message.user_message_id);
    if (!converted) {
      log::warn(kTarget,
                std::format("stream: ignore conversion failed: {}", to_string(converted.error())));
    }
  }
  const core::PersonaTraits traits = prompt::persona_traits(input.persona);
  const events::CurrentEvents current = co_await read_current(
      state.pool, message.instance_id, message.user_message_id, traits.cycle_health());
  const bool offline_now = current.foreground && core::is_offline(current.foreground->kind, traits);
  const bool ghosting = state.model_config->pde_ghosting_enabled() && !on_date;
  if (ghosting && offline_now) {
    // She is out of reach: a silence of circumstance, which counts for nothing.
    warn_failed(co_await repo::chat::mark_user_message_ghosted(state.pool, message.user_message_id),
                "ghost mark");
    send_ghost(sink);
    sink(ProtocolFrame::Final{.tier = message.tier});
    co_return;
  }

  prompt::EventLines event_lines;
  event_lines.just_now = co_await read_just_now(state.pool, message.session_id, message.instance_id,
                                                current.at, core::offline_kinds(traits));
  if (on_date &&
      turn->activity->status_at(core::utc_now()) == repo::activity::ActivityStatus::Ongoing) {
    event_lines.date = prompt::date_line(turn->activity->place, turn->activity->content);
  }

  const bool period_refused = rules_before_judge(input, traits, current, offline_now, *rng);
  repo::scene_state::SceneBefore scene_before =
      co_await read_scene_before(state.pool, message.instance_id, message.user_message_id);
  core::ActionPlan plan = apply_ghosting_killswitch(core::decide(input), ghosting, input);
  plan.refusal_free = period_refused;

  // The five rolls of the turn's tone, drawn on every turn; no tone is on.
  for (int roll = 0; roll < 5; ++roll) {
    static_cast<void>(gen_f64(*rng));
  }
  if (!plan.reply_mode && core::bears_text(plan.action_type)) {
    plan.nudges = prompt::roll_nudges(&input.affinity, message.affinity_scope, *rng);
  }

  if (auto frame = body_state_frame(message.user_message_id, given_effects)) {
    sink(std::move(*frame));
  }
  if (plan.action_type == ActionType::Ghost) {
    warn_failed(co_await repo::chat::mark_user_message_ghosted(state.pool, message.user_message_id),
                "ghost mark");
    const auto counted = co_await repo::affinity::record_ghost(state.pool, *std::move(affinity),
                                                               message.user_message_id);
    if (!counted) {
      log::warn(kTarget,
                std::format("stream: record_ghost failed: {}", store::to_string(counted.error())));
    }
    send_ghost(sink);
  }
  if (plan.action_type != ActionType::ReplyText) {
    sink(ProtocolFrame::Final{.tier = message.tier});
    co_return;
  }

  event_lines.under_way = prompt::events_reply_text_starting(current, std::nullopt, pair.compatible,
                                                             prompt::music_taste(input.persona));
  turn::TurnFacts facts{
      .before = std::move(scene_before),
      .event_lines = std::move(event_lines),
      .body_state = prompt::body_state(given_effects),
      .engine_clothing = engine_clothing(input.persona, pair, *rng),
      .user_image = std::nullopt,
  };
  auto reply = co_await build_reply_request_with(
      state, input, plan, message.session_id, message.user_id, message.instance_id,
      message.user_message_id, prompt::NowContext{.now = core::utc_now()}, true, facts, true);
  if (!reply) {
    sink(internal_error(std::format("build_reply_request failed: {}", to_string(reply.error()))));
    co_return;
  }
  std::vector<byok::ChatHop> chain = byok::reply_chain(reply->request, in.byok);
  if (state.config->prompt_log_dir) {
    std::vector<std::string> labels;
    labels.reserve(chain.size());
    for (const byok::ChatHop& hop : chain) {
      labels.push_back(hop.audit);
    }
    prompt_log::spawn_write(*state.config->prompt_log_dir,
                            {
                                .ts = core::utc_now(),
                                .session_id = message.session_id,
                                .user_message_id = message.user_message_id,
                                .chain = std::move(labels),
                                .request = reply->request,
                            });
  }

  const auto outcome = co_await drive_chat_burst_for(
      BurstInputs{
          .state = state,
          .session_id = message.session_id,
          .user_message_id = message.user_message_id,
          .plan_action = ActionType::ReplyText,
          .req = std::move(reply->request),
          .chain = std::move(chain),
          .display_override = state.model_config->display_override(handlers::CHAT_TASK),
          .trait_tags = reply->injected_tags,
          .tier = message.tier,
          .memory_scope = message.memory_scope,
          .affinity_scope = message.affinity_scope,
      },
      sink);
  if (!outcome) {
    co_return;
  }
  // An empty reply is no answer: it neither counts as a ghost nor ends a streak of them.
  if (!outcome->ghost_fallback) {
    warn_failed(co_await reset_ghost_streak(state.pool, turn->relationship), "ghost streak reset");
  }
  SplitFailures failures = split_failures(outcome->failures);
  std::optional<std::vector<std::string>> injected;
  if (!reply->injected_tags.empty()) {
    injected = std::move(reply->injected_tags);
  }
  sink(ProtocolFrame::Final{
      .filtered = outcome->filtered,
      .prompt_injected = std::move(injected),
      .tier = message.tier,
      .retries_chat = outcome->retries_chat,
      .retries_filter = 0,
      .llm_attempts = std::move(failures.llm_attempts),
      .gateway_errors = std::move(failures.gateway_errors),
  });

  std::optional<SecretaryTurn> secretary;
  if (!on_date) {
    secretary = SecretaryTurn{
        .user_image = facts.user_image,
        .stored_place = facts.before.place,
        .romance_compatible = pair.compatible,
    };
  }
  const asio::any_io_executor executor = co_await asio::this_coro::executor;
  spawn_post_process(executor, PostProcessInputs{
                                   .state = state,
                                   .session_id = message.session_id,
                                   .user_id = message.user_id,
                                   .instance_id = message.instance_id,
                                   .persona = input.persona,
                                   .event = message.to_event(),
                                   .plan = std::move(plan),
                                   .produced = outcome->produced,
                                   .secretary = std::move(secretary),
                                   .reaction = ReactionTurn{.user_image = facts.user_image},
                               });
}

void replay_stream(const AppState& state, bool ghost,
                   const std::vector<repo::chat::ReplayMessage>& rows, const FrameSink& sink) {
  if (ghost) {
    send_ghost(sink);
    sink(ProtocolFrame::Final{});
    return;
  }
  const auto display = state.model_config->display_override(handlers::CHAT_TASK);
  for (const repo::chat::ReplayMessage& row : rows) {
    const std::string id = ulid_string(row.msg.id);
    ProtocolFrame::Meta meta{.message_id = id, .speaker_session_id = row.msg.speaker_session_id};
    if (row.msg.channel == "product_qa") {
      meta.action_type = FrameActionType::ProductQa;
    }
    if (row.model) {
      const std::string bare = llm::provider::bare_model_id(*row.model);
      const auto slug = llm::provider::split_model_slug(*row.model);
      // A reply served by a user's own endpoint always names its model.
      if (slug && slug->second == llm::byok::AUDIT_LABEL) {
        meta.model = bare;
      } else if (display) {
        meta.model = display->display(bare);
      }
    }
    if (row.msg.continues_from_message_id) {
      meta.continues_from = ulid_string(*row.msg.continues_from_message_id);
    }
    sink(std::move(meta));
    if (!row.msg.content.empty()) {
      sink(ProtocolFrame::Delta{.message_id = id, .content = row.msg.content});
    }
    std::string_view fallback_reason;
    if (row.msg.metadata) {
      const auto reason = row.msg.metadata->find("fallback_reason");
      if (reason != row.msg.metadata->end() && reason->is_string()) {
        fallback_reason = reason->get_ref<const std::string&>();
      }
    }
    sink(ProtocolFrame::Done{
        .message_id = id,
        .truncated = row.msg.truncated,
        .usage = filter_usage_keys(row.usage, state.config->openrouter_usage_hidden_keys),
        .generation_id = row.msg.generation_id,
        .ghost_fallback = fallback_reason == "regex_strip" || fallback_reason == "empty_completion",
    });
  }
  const bool product_qa =
      std::ranges::any_of(rows, [](const auto& row) { return row.msg.channel == "product_qa"; });
  if (!rows.empty() && !product_qa &&
      std::ranges::all_of(rows, [](const auto& row) { return row.msg.truncated; })) {
    sink(ProtocolFrame::Error{
        .code = StreamErrorCode::UpstreamUnavailable,
        .retryable = true,
        .message = "all fallback models truncated (replayed)",
        .user_message = "AI 服务暂时不可用，稍后再试",
    });
    return;
  }
  sink(ProtocolFrame::Final{});
}

} // namespace eros::server::pipeline
