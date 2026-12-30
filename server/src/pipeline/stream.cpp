// SPDX-License-Identifier: MIT
#include "pipeline/stream.hpp"

#include "abort_on_drop.hpp"
#include "app_state.hpp"
#include "byok.hpp"
#include "cancelled.hpp"
#include "error.hpp"
#include "log.hpp"
#include "pipeline/action_rules.hpp"
#include "pipeline/activity.hpp"
#include "pipeline/burst.hpp"
#include "pipeline/fail_open.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/handlers.hpp"
#include "pipeline/image_compose.hpp"
#include "pipeline/input_filter.hpp"
#include "pipeline/judge.hpp"
#include "pipeline/life_choice.hpp"
#include "pipeline/output_filter.hpp"
#include "pipeline/picture_prompt.hpp"
#include "pipeline/picture_state.hpp"
#include "pipeline/post_process.hpp"
#include "pipeline/product_answer.hpp"
#include "pipeline/reply_facts.hpp"
#include "pipeline/reply_request.hpp"
#include "pipeline/scene.hpp"
#include "pipeline/signals.hpp"
#include "pipeline/transcript.hpp"
#include "pipeline/turn.hpp"
#include "pipeline/turn_context.hpp"
#include "pipeline/turn_plan.hpp"
#include "pipeline/turn_rules.hpp"
#include "pipeline/vision.hpp"
#include "prompt/prompt.hpp"
#include "prompt_log.hpp"
#include "rng.hpp"
#include "routes/views.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/effects.hpp"
#include "eros/core/events.hpp"
#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tone.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/byok.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter_types.hpp"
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
#include <iterator>
#include <memory>
#include <optional>
#include <span>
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
using llm::failure::AttemptFailure;
using log::kTarget;

template <class T> const T* pointer(const std::optional<T>& value) {
  return value ? &*value : nullptr;
}

// A turn met with silence: a message with nothing in it.
void send_ghost(const FrameSink& sink) {
  const std::string id = ulid_string(new_ulid());
  sink(ProtocolFrame::Meta{.message_id = id, .action_type = FrameActionType::Ghost});
  sink(ProtocolFrame::Done{.message_id = id});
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

// The `final` frame of a turn, with what failed on the way.
ProtocolFrame::Final final_frame(const PersistedUserMessage& message,
                                 std::span<const AttemptFailure> failures) {
  SplitFailures split = split_failures(failures);
  return {
      .tier = message.tier,
      .llm_attempts = std::move(split.llm_attempts),
      .gateway_errors = std::move(split.gateway_errors),
  };
}

asio::awaitable<events::CurrentEvents> read_current(store::Pool pool, core::Uuid instance_id,
                                                    core::Uuid user_message_id,
                                                    std::optional<core::Health> period) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await read_or(
      events::current(pool, instance_id, user_message_id, core::utc_now(), period), "event read",
      events::CurrentEvents::none(core::utc_now()));
}

// What her events leave to be said: an offline stretch she has not explained, a separation she is
// back from, a false alarm not yet resolved, and a date just over.
struct RecentEvents {
  std::optional<events::EventRecord> offline;
  std::optional<std::pair<events::EventRecord, bool>> separation;
  std::optional<events::EventRecord> scare;
  std::optional<repo::activity::ActivityRecord> date_back;
};

asio::awaitable<RecentEvents> read_recent(Turn turn) {
  const store::Pool& pool = turn->state.pool;
  const core::Uuid session = turn->message.session_id;
  const core::Uuid instance = turn->message.instance_id;
  const core::Timestamp at = turn->current.at;
  RecentEvents out;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  out.offline = co_await read_or(
      events::unexplained_offline(pool, session, instance, at, core::offline_kinds(turn->traits)),
      "offline read");
  out.separation = co_await read_or(events::unreturned_separation(pool, session, instance, at),
                                    "separation read");
  out.scare = co_await read_or(events::unresolved_scare(pool, session, instance, at), "scare read");
  out.date_back =
      co_await read_or(repo::activity::returned_from(pool, session, at), "date return read");
  co_return out;
}

// The turn's reply request, in the tone it drew.
asio::awaitable<std::expected<ReplyRequest, AppError>>
reply_request(Turn turn, core::ActionPlan plan, turn::TurnFacts facts, core::Tone tone) {
  const PersistedUserMessage& message = turn->message;
  const auto now = prompt::NowContext::for_user(message.user_locale, core::utc_now());
  if (core::on_emotional_template(tone)) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_return co_await build_emotional_reply_request(
        turn->state, turn->input, std::move(plan), message.session_id, message.user_id,
        message.instance_id, message.user_message_id, now, std::move(facts), tone);
  }
  co_return co_await build_reply_request_with(
      turn->state, turn->input, std::move(plan), message.session_id, message.user_id,
      message.instance_id, message.user_message_id, now, true, std::move(facts), true, tone);
}

// The user's message through the input filter, on a turn its dice take; a message that is an
// action alone has nothing to rewrite. `transcript` is the judge's, empty when none was read.
asio::awaitable<FilteredInput> filter_input(Turn turn, std::string transcript, Rng* rng) {
  const PersistedUserMessage& message = turn->message;
  if (message.action && core::trim(message.content).empty()) {
    co_return FilteredInput{};
  }
  auto filter = turn->state.model_config->resolve_input_filter();
  if (!filter || gen_f64(*rng) >= filter->probability) {
    co_return FilteredInput{};
  }
  if (transcript.empty()) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    JudgeTranscript read = co_await build_input_filter_transcript(
        turn->state.pool, message.session_id, message.user_message_id, turn->pair.compatible);
    transcript = std::move(read.transcript);
  }
  co_return co_await filter_user_message(turn->state, message.session_id, message.user_message_id,
                                         std::move(*filter), std::move(transcript),
                                         message.content);
}

void log_prompt(const Turn& turn, const std::vector<byok::ChatHop>& chain,
                const llm::openrouter::ChatRequest& request) {
  if (!turn->state.config->prompt_log_dir) {
    return;
  }
  std::vector<std::string> labels;
  labels.reserve(chain.size());
  for (const byok::ChatHop& hop : chain) {
    labels.push_back(hop.audit);
  }
  prompt_log::spawn_write(*turn->state.config->prompt_log_dir,
                          {
                              .ts = core::utc_now(),
                              .session_id = turn->message.session_id,
                              .user_message_id = turn->message.user_message_id,
                              .chain = std::move(labels),
                              .request = request,
                          });
}

// What the reply arm has of the turn once it is decided.
struct ReplyInputs {
  core::ActionPlan plan;
  std::optional<core::Tone> tone;
  TurnRules rules;
  turn::TurnFacts facts;
  // The judge's; empty when none was read.
  JudgeTranscript transcript;
  std::shared_ptr<const byok::ByokTurn> byok;
  // The judge's failures, then the scene director's.
  std::vector<AttemptFailure> failures;
};

// The picture of the turn, as its facts stand. `scene` is the judge's transcript for a picture.
PictureAsk ask_for_picture(const TurnContext& turn, core::ActionPlan plan, std::string scene,
                           turn::TurnFacts facts) {
  const std::string_view source = compose_source(plan.action_type);
  return {
      .persona = turn.input.persona,
      .plan = std::move(plan),
      .image = turn.message.image,
      .scene = std::move(scene),
      .user_id = turn.message.user_id,
      .session_id = turn.message.session_id,
      .source = source,
      .facts = std::move(facts),
  };
}

// A turn that has answered, with a message or without one.
struct Answered {
  // With the caption of the picture that was sent.
  core::ActionPlan plan;
  TurnRules rules;
  turn::TurnFacts facts;
  std::vector<ProducedMessage> produced;
  ProtocolFrame::Final last;
  // Her answer to the action is stored already, with the date it opened.
  bool answer_stored = false;
};

// Her place, the `final` frame, her answer to the action, and the post-processing.
asio::awaitable<void> close_turn(Turn turn, Answered in, FrameSink sink, Rng* rng) {
  const AppState& state = turn->state;
  const PersistedUserMessage& message = turn->message;
  if (!in.produced.empty() && in.facts.event_lines.scene) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await scene::keep_place(state, message.session_id, message.instance_id,
                               message.user_message_id, *in.facts.event_lines.scene);
  }
  sink(std::move(in.last));

  // Her answer is stored right before the post-processing that reads it, and not at all by a turn
  // that ended in an `error`.
  if (in.plan.action_response && !in.answer_stored) {
    co_await store_action_response(state.pool, ActionAnswer{
                                                   .user_message_id = message.user_message_id,
                                                   .session_id = message.session_id,
                                                   .instance_id = message.instance_id,
                                                   .action = message.action,
                                                   .timezone = message.user_locale.timezone,
                                                   .response = *in.plan.action_response,
                                                   .on_date = turn->on_date,
                                                   .relationship = in.rules.status_session,
                                                   .tuning = state.config->affinity_tuning,
                                                   .roll = gen_f64(*rng),
                                               });
  }
  std::optional<SecretaryTurn> secretary;
  if (!turn->on_date) {
    secretary = SecretaryTurn{
        .scene = std::move(in.facts.event_lines.scene),
        .user_image = in.facts.user_image,
        .stored_place = std::move(in.facts.before.place),
        .romance_compatible = turn->pair.compatible,
    };
  }
  const asio::any_io_executor executor = co_await asio::this_coro::executor;
  spawn_post_process(executor,
                     PostProcessInputs{
                         .state = state,
                         .session_id = message.session_id,
                         .user_id = message.user_id,
                         .instance_id = message.instance_id,
                         .persona = turn->input.persona,
                         .event = message.to_event(),
                         .plan = std::move(in.plan),
                         .produced = std::move(in.produced),
                         .user_locale = message.user_locale,
                         .secretary = std::move(secretary),
                         .reaction = ReactionTurn{.user_image = std::move(in.facts.user_image)},
                     });
}

// The `reply_image` turn: a picture and no words. What the user sent is neither described nor
// filtered.
asio::awaitable<void> reply_with_picture(Turn turn, ReplyInputs in, FrameSink sink, Rng* rng) {
  const store::Pool& pool = turn->state.pool;
  const PersistedUserMessage& message = turn->message;
  const core::Uuid id = new_ulid();
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  DelegatedImagePrompt picture = co_await build_delegated_image_prompt(
      turn->state, ask_for_picture(*turn, in.plan, std::move(in.transcript.scene), in.facts));
  core::Value metadata = core::Value::object();
  metadata["image"] = build_delegated_image_marker(picture.marker(in.plan.image_ref));
  std::vector<repo::chat::AssistantInsert> rows;
  rows.push_back({
      .id = id,
      .content = "",
      .assistant_action_type = "reply",
      .continues_from_message_id = std::nullopt,
      .truncated = false,
      .generation_id = std::nullopt,
      .filter_audit = std::nullopt,
      .metadata = std::move(metadata),
      .llm_attempts = std::nullopt,
      .gateway_errors = std::nullopt,
      .speaker_session_id = std::nullopt,
  });
  const auto stored = co_await repo::chat::insert_assistant_batch(
      pool, message.session_id, message.user_message_id, std::move(rows));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!stored) {
    log::warn(kTarget,
              std::format("stream(image): persist failed: {}", store::to_string(stored.error())));
  }
  for (ProtocolFrame& frame : delegated_image_only_frames(
           ulid_string(id), picture.composed_prompt, in.plan.image_ref, picture.aspect_ratio)) {
    sink(std::move(frame));
  }
  co_await write_or_warn(reset_ghost_streak(pool, turn->relationship), "ghost streak reset");

  std::vector<AttemptFailure> failures = std::move(in.failures);
  std::ranges::move(picture.failures, std::back_inserter(failures));
  in.plan.image_caption = std::move(picture.caption);
  // Without a text, the caption stands for her words in what reads the turn afterwards.
  std::vector<ProducedMessage> produced;
  produced.push_back({.message_id = id, .full_text = "", .action = ActionType::ReplyImage});
  co_await close_turn(turn,
                      Answered{
                          .plan = std::move(in.plan),
                          .rules = in.rules,
                          .facts = std::move(in.facts),
                          .produced = std::move(produced),
                          .last = final_frame(message, failures),
                      },
                      sink, rng);
}

// What became of an accepted invitation.
struct OpenedDate {
  // Her answer is stored, whether or not the date could be opened.
  bool answer_stored = false;
  std::optional<routes::ActivityView> activity;
};

// The date an accepted invitation opens, once her reply is stored. None on any other turn, when a
// date of hers is still to end, and when it failed.
asio::awaitable<OpenedDate> open_date(Turn turn, std::optional<core::ActionResponse> response) {
  const PersistedUserMessage& message = turn->message;
  const auto* date =
      message.action ? std::get_if<core::UserAction::Date>(&message.action->value) : nullptr;
  OpenedDate out;
  if (date == nullptr || response != core::ActionResponse::Accept) {
    co_return out;
  }
  const core::Timestamp now = core::utc_now();
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto opened = co_await repo::activity::accept(turn->state.pool,
                                                      {
                                                          .session_id = message.session_id,
                                                          .user_id = message.user_id,
                                                          .instance_id = message.instance_id,
                                                          .message_id = message.user_message_id,
                                                          .duration = date->duration,
                                                          .place = date->place,
                                                          .content = date->content,
                                                      },
                                                      now);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!opened) {
    log::warn(kTarget,
              std::format("stream: date open failed: {}", store::to_string(opened.error())));
    co_return out;
  }
  out.answer_stored = true;
  if (*opened) {
    out.activity = routes::ActivityView::from_record(**opened, now);
  }
  co_return out;
}

// The reply: her words streamed, then the picture of a `reply_text_image` turn, then what the turn
// leaves behind.
asio::awaitable<void> reply(Turn turn, ReplyInputs in, FrameSink sink, Rng* rng) {
  const AppState& state = turn->state;
  const PersistedUserMessage& message = turn->message;
  turn::TurnFacts& facts = in.facts;
  if (message.image_url) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    facts.user_image =
        co_await describe_picture(state, PictureMessage{
                                             .user_id = message.user_id,
                                             .session_id = message.session_id,
                                             .user_message_id = message.user_message_id,
                                             .image_url = *message.image_url,
                                             .caption = message.content,
                                         });
  }
  FilteredInput filtered = co_await filter_input(turn, std::move(in.transcript.transcript), rng);
  if (filtered.user_text) {
    facts.user_text = std::move(*filtered.user_text);
  }

  // Composed while she writes, from the text and the picture as her model reads them. A turn that
  // ends before it sends the picture gives it up.
  std::optional<PictureAsk> picture_ask;
  std::optional<AbortOnDrop<DelegatedImagePrompt>> early;
  if (in.plan.action_type == ActionType::ReplyTextImage) {
    picture_ask = ask_for_picture(*turn, in.plan, std::move(in.transcript.scene), facts);
    early.emplace(co_await asio::this_coro::executor,
                  build_delegated_image_prompt(state, *picture_ask));
  }

  auto built = co_await reply_request(turn, in.plan, facts, in.tone.value_or(core::Tone::Default));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!built) {
    sink(internal_error(std::format("build_reply_request failed: {}", to_string(built.error()))));
    co_return;
  }
  std::vector<byok::ChatHop> chain = byok::reply_chain(built->request, in.byok);
  log_prompt(turn, chain, built->request);

  auto output_filter = state.model_config->resolve_output_filter(message.tier);
  std::optional<double> random_draw;
  if (output_filter && output_filter->trigger.random) {
    random_draw = gen_f64(*rng);
  }
  auto outcome = co_await drive_chat_burst_for(
      BurstInputs{
          .state = state,
          .session_id = message.session_id,
          .user_message_id = message.user_message_id,
          .plan_action = in.plan.action_type,
          .req = std::move(built->request),
          .chain = std::move(chain),
          .display_override = state.model_config->display_override(handlers::CHAT_TASK),
          .trait_tags = built->injected_tags,
          .tier = message.tier,
          .memory_scope = message.memory_scope,
          .affinity_scope = message.affinity_scope,
          .filter = std::move(output_filter),
          .random_draw = random_draw,
          .tone = in.tone,
      },
      sink);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!outcome) {
    co_return;
  }
  // An empty reply is no answer: it neither counts as a ghost nor ends a streak of them.
  if (!outcome->ghost_fallback) {
    co_await write_or_warn(reset_ghost_streak(state.pool, turn->relationship),
                           "ghost streak reset");
  }

  // In the order the calls were made, the picture's last.
  std::vector<AttemptFailure> failures = std::move(in.failures);
  std::ranges::move(filtered.failures, std::back_inserter(failures));
  std::ranges::move(outcome->failures, std::back_inserter(failures));
  if (early && picture_ask && !outcome->produced.empty()) {
    const core::Uuid id = outcome->produced.back().message_id;
    DelegatedImagePrompt picture = co_await join_picture(&*early, state, std::move(*picture_ask));
    const auto merged = co_await repo::chat::merge_assistant_image_meta(
        state.pool, message.session_id, id,
        build_delegated_image_marker(picture.marker(in.plan.image_ref)));
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    if (!merged) {
      log::warn(kTarget, std::format("stream(text_image): merge marker failed: {}",
                                     store::to_string(merged.error())));
    }
    sink(build_image_request_frame(ulid_string(id), picture.composed_prompt, in.plan.image_ref,
                                   std::move(picture.aspect_ratio)));
    std::ranges::move(picture.failures, std::back_inserter(failures));
    in.plan.image_caption = std::move(picture.caption);
  }

  ProtocolFrame::Final last = final_frame(message, failures);
  last.filtered = outcome->filtered;
  if (!built->injected_tags.empty()) {
    last.prompt_injected = std::move(built->injected_tags);
  }
  last.retries_chat = outcome->retries_chat;
  last.retries_filter = outcome->retries_filter;
  OpenedDate date = co_await open_date(turn, in.plan.action_response);
  last.activity = std::move(date.activity);
  co_await close_turn(turn,
                      Answered{
                          .plan = std::move(in.plan),
                          .rules = in.rules,
                          .facts = std::move(facts),
                          .produced = std::move(outcome->produced),
                          .last = std::move(last),
                          .answer_stored = date.answer_stored,
                      },
                      sink, rng);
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
              .action = action,
              .outfit = outfit,
              .fkk = fkk,
          },
  };
}

std::optional<ProtocolFrame> body_state_frame(core::Uuid user_message_id,
                                              const std::vector<core::ActiveEffect>& effects,
                                              const std::optional<core::Needs>& needs) {
  if (effects.empty() && !needs) {
    return std::nullopt;
  }
  return ProtocolFrame::BodyState{
      .user_message_id = user_message_id,
      .effects = effects,
      .needs = needs,
  };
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
  const auto broken = [&sink](const std::string& text) {
    log::warn(kTarget, "stream: " + text);
    sink(internal_error(text));
  };
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto session = co_await activity::turn_session(state.pool, message.session_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!session) {
    broken(std::format("turn session read failed: {}", store::to_string(session.error())));
    co_return;
  }
  const bool on_date = session->activity.has_value();
  auto affinity = co_await repo::affinity::load_or_create(state.pool, session->relationship,
                                                          message.user_id, message.instance_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!affinity) {
    broken(std::format("affinity load failed: {}", store::to_string(affinity.error())));
    co_return;
  }
  affinity->apply_time_decay();
  affinity->refresh_endpoints(state.config->affinity_tuning);
  const core::ConversationSignals signals = co_await compute_signals_for_session(
      state.pool, message.session_id, *affinity, message.user_message_id);

  auto context = std::make_shared<TurnContext>(TurnContext{
      .state = state,
      .message = message,
      .input =
          {
              .event = message.to_event(),
              .affinity = *affinity,
              .persona = std::move(in.persona),
              .signals = signals,
          },
      .relationship = session->relationship,
      .on_date = on_date,
      .pair = core::pair_read(message.affinity_scope, affinity->chemistry_score()),
      .traits = core::PersonaTraits(),
      .effects = {},
      .prior_needs = {},
      .current = events::CurrentEvents::none(core::utc_now()),
      // A deployment with ghosting off never goes silent, and neither does she on a date.
      .ghosting = state.model_config->pde_ghosting_enabled() && !on_date,
  });
  const core::CompanionPersona& persona = context->input.persona;
  context->traits = prompt::persona_traits(persona);
  context->effects = co_await read_or(
      handlers::load_effects(state.pool, session->relationship, message.user_message_id),
      "lingering effects read");
  if (state.model_config->pde_enabled()) {
    context->prior_needs = co_await read_or(
        handlers::load_needs(state.pool, message.instance_id, message.user_message_id,
                             core::utc_now(), prompt::persona_habits(persona)),
        "needs read");
  }
  // Only an ordinary message answers a choice of hers, and before the events are read, so that
  // this very turn sees what became of it.
  if (!message.action && !on_date) {
    const auto converted = co_await life_choice::convert_ignored_ask(
        state, message.session_id, message.instance_id, message.user_message_id);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    if (!converted) {
      log::warn(kTarget,
                std::format("stream: ignore conversion failed: {}", to_string(converted.error())));
    }
  }
  context->current = co_await read_current(state.pool, message.instance_id, message.user_message_id,
                                           context->traits.cycle_health());
  context->offline_now = context->current.foreground &&
                         core::is_offline(context->current.foreground->kind, context->traits);
  const Turn turn = std::move(context);
  if (!message.action && !message.force_image() && turn->ghosting && turn->offline_now) {
    // She is out of reach: a silence of circumstance, which counts for nothing.
    co_await write_or_warn(
        repo::chat::mark_user_message_ghosted(state.pool, message.user_message_id), "ghost mark");
    send_ghost(sink);
    sink(final_frame(message, {}));
    co_return;
  }

  const RecentEvents recent = co_await read_recent(turn);
  prompt::EventLines event_lines;
  event_lines.just_now = prompt::just_now_text(pointer(recent.offline), pointer(recent.separation),
                                               pointer(recent.scare), pointer(recent.date_back));
  if (on_date &&
      session->activity->status_at(core::utc_now()) == repo::activity::ActivityStatus::Ongoing) {
    event_lines.date = prompt::date_line(session->activity->place, session->activity->content);
  }

  JudgeInputs ask;
  ask.image_executor = image_capability_available(message.image.has_value(), *state.model_config);
  ask.pde = state.model_config->resolve_pde();
  std::optional<llm::model_config::ResolvedScene> director;
  if (!on_date) {
    director = state.model_config->resolve_scene_director();
  }
  if (ask.pde && state.model_config->product_qa_enabled()) {
    const auto pairs =
        co_await read_or(repo::chat::recent_product_qa_pairs(state.pool, message.session_id,
                                                             message.user_message_id, 3),
                         "recent_product_qa_pairs");
    ask.product_qa_recent = render_product_qa_pairs(pairs);
  }
  const bool picture_turn =
      ask.image_executor && message.action && is_picture_action(*message.action);
  if (ask.pde || message.force_image() || picture_turn || director) {
    ask.transcript = co_await build_input_filter_transcript(
        state.pool, message.session_id, message.user_message_id, turn->pair.compatible);
  }
  ask.body_state = prompt::body_state(turn->effects);
  ask.event = prompt::events_judge_text(turn->current, pointer(recent.offline),
                                        pointer(recent.separation), pointer(recent.scare),
                                        pointer(recent.date_back), turn->pair.compatible);

  const TurnRules rules = co_await settle_rules(turn, rng);
  repo::scene_state::SceneBefore scene_before =
      co_await scene::before(state, message.instance_id, message.user_message_id, core::utc_now());
  // The scene director works while the judge does, under one limit for its whole chain. A turn that
  // does not get as far as its answer gives it up.
  const asio::any_io_executor executor = co_await asio::this_coro::executor;
  std::optional<AbortOnDrop<scene::Directed>> direction;
  if (director) {
    direction.emplace(
        executor,
        scene::direct(state, *director, persona, message.session_id,
                      scene::DirectorAsk{
                          .current_state =
                              picture_state_of(turn->current, std::nullopt, turn->pair.compatible),
                          .just_now = event_lines.just_now,
                          .now = prompt::NowContext::for_user(message.user_locale, core::utc_now()),
                          .action = action_text(turn->input, rules.decided),
                          .transcript = ask.transcript.transcript,
                          .latest = message.content,
                          .stored_place = scene_before.place,
                      },
                      FILTER_TIMEOUT));
  }

  JudgeTranscript transcript = ask.transcript;
  const std::optional<std::string> body_state = ask.body_state;
  std::string product_qa_recent = ask.product_qa_recent.value_or("");
  TurnDecision decision = co_await decide_turn(turn, rules, std::move(ask), sink, rng);
  core::ActionPlan& plan = decision.plan;
  if (!core::is_text_reply(plan.action_type)) {
    direction.reset();
  }
  if (plan.action_response) {
    sink(ProtocolFrame::ActionResponse{
        .user_message_id = message.user_message_id,
        .response = *plan.action_response,
    });
  }
  if (auto frame = body_state_frame(message.user_message_id, turn->effects, decision.needs)) {
    sink(std::move(*frame));
  }

  if (plan.action_type == ActionType::Ghost) {
    co_await write_or_warn(
        repo::chat::mark_user_message_ghosted(state.pool, message.user_message_id), "ghost mark");
    const auto counted = co_await repo::affinity::record_ghost(state.pool, *std::move(affinity),
                                                               message.user_message_id);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    if (!counted) {
      log::warn(kTarget,
                std::format("stream: record_ghost failed: {}", store::to_string(counted.error())));
    }
    send_ghost(sink);
    sink(final_frame(message, decision.failures));
    co_return;
  }
  if (plan.action_type == ActionType::ProductQa) {
    // The plan has this action only while the task is configured.
    auto config = state.model_config->resolve_product_qa();
    co_await answer_product_question(
        ProductQuestion{
            .state = state,
            .session_id = message.session_id,
            .user_message_id = message.user_message_id,
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
            .config = std::move(config).value(),
            .question = message.content,
            .recent = std::move(product_qa_recent),
            .tier = message.tier,
            .failures = std::move(decision.failures),
        },
        sink);
    co_return;
  }
  if (!core::is_text_reply(plan.action_type)) {
    sink(final_frame(message, decision.failures));
    co_return;
  }

  FactsAsk facts_ask{
      .plan = plan,
      .act = placed_act(*turn, plan.action_response),
      .before = std::move(scene_before),
      .event_lines = std::move(event_lines),
      .body_state = body_state,
      .needs = std::move(decision.needs_text),
      .directed = director.has_value(),
      .scene = std::nullopt,
  };
  if (direction) {
    facts_ask.starts = co_await starts_together(turn, facts_ask.act);
    auto directed = co_await direction->join();
    if (directed) {
      auto [place, failed] = scene::settle(executor, state, message.instance_id, message.session_id,
                                           message.user_message_id, std::move(*directed),
                                           plan.action_response, facts_ask.starts);
      facts_ask.scene = std::move(place);
      std::ranges::move(failed, std::back_inserter(decision.failures));
    } else {
      log::warn(kTarget, std::format("stream: scene director join failed: {}",
                                     message_of(directed.error())));
    }
  }
  turn::TurnFacts facts = co_await settle_facts(turn, std::move(facts_ask), rng);
  const auto answer = plan.action_type == ActionType::ReplyImage ? &reply_with_picture : &reply;
  co_await answer(turn,
                  ReplyInputs{
                      .plan = std::move(plan),
                      .tone = decision.tone,
                      .rules = rules,
                      .facts = std::move(facts),
                      .transcript = std::move(transcript),
                      .byok = std::move(in.byok),
                      .failures = std::move(decision.failures),
                  },
                  sink, rng);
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
