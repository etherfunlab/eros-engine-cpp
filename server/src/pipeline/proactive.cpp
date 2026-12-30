// SPDX-License-Identifier: MIT
#include "pipeline/proactive.hpp"

#include "app_state.hpp"
#include "byok.hpp"
#include "cancelled.hpp"
#include "error.hpp"
#include "log.hpp"
#include "pipeline/burst.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/handlers.hpp"
#include "pipeline/image_compose.hpp"
#include "pipeline/picture_prompt.hpp"
#include "pipeline/picture_state.hpp"
#include "pipeline/proactive_cue.hpp"
#include "pipeline/reply_request.hpp"
#include "pipeline/scene.hpp"
#include "pipeline/signals.hpp"
#include "pipeline/transcript.hpp"
#include "pipeline/turn.hpp"
#include "prompt/prompt.hpp"
#include "rng.hpp"
#include "routes/views.hpp"
#include "timeout.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/debug_str.hpp"
#include "eros/core/effects.hpp"
#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tone.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/byte_bpe.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/llm/output_regex.hpp"
#include "eros/llm/provider.hpp"
#include "eros/llm/stream_scrub.hpp"
#include "eros/store/error.hpp"
#include "eros/store/repo/activity.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/events.hpp"
#include "eros/store/repo/life_choices.hpp"
#include "eros/store/repo/scene_state.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::pipeline::proactive {

namespace asio = boost::asio;

namespace {

namespace chat = store::repo::chat;
namespace events = store::repo::events;
using core::Tone;
using llm::failure::AttemptFailure;
using llm::failure::GatewayError;
using llm::failure::GatewayKind;
using llm::openrouter::DeltaChunk;
using llm::openrouter::DeltaStream;
using log::kTarget;
using Clock = std::chrono::steady_clock;

template <class T> using Outcome = asio::awaitable<std::expected<T, AppError>>;

// The `?` of a repository call, past which a cancelled caller does not get.
template <class T> Outcome<T> lifted(asio::awaitable<std::expected<T, store::Error>> call) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  std::expected<T, store::Error> out = co_await std::move(call);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  co_return std::move(out).transform_error(AppError::sqlx);
}

// The request for her message, ready to send, and what its picture reads of the same moment.
struct Prepared {
  llm::openrouter::ChatRequest request;
  core::ActionPlan plan;
  std::vector<std::string> injected_tags;
  // The row's `metadata.tone`: `Default` on a message that lost its roll for `erotic` and has no
  // tone of its own; none when no roll was made.
  std::optional<Tone> tone;
  // The pair's chemistry after decay.
  double chemistry = 0.0;
  store::repo::scene_state::SceneBefore before;
  // The place carried from before.
  std::optional<std::string> last_scene;
};

core::ActionPlan plan_of(const Occasion& occasion) {
  const auto* event = std::get_if<Occasion::Event>(&occasion.value);
  return {
      .action_type = core::ActionType::ReplyText,
      .reply_style = core::ReplyStyle::Neutral,
      .affinity_deltas = core::AffinityDeltas(),
      .energy_cost = 0.0,
      .context_hints = {},
      .reply_mode = std::nullopt,
      .nudges = core::TurnNudges(),
      // As a chat turn's named outfit: in the prompt and, with a picture, in the composer's.
      .clothing = event != nullptr ? event_clothing(event->kind, event->outfit) : std::nullopt,
      .image_caption = std::nullopt,
      .image_ref = core::ImageRef::Previous,
      .aspect_ratio = std::nullopt,
      .action_response = std::nullopt,
      .refusal_free = false,
  };
}

// What the reply renders of her events at the request's moment. The event the message starts is not
// among them: only its picture counts it. `greeting` is in the frame that awaits this.
Outcome<turn::TurnFacts> facts_of(const AppState& state, const Greeting& greeting,
                                  const core::PersonaTraits& traits, bool compatible) {
  const store::Pool& pool = state.pool;
  const core::Uuid session_id = greeting.session_id;
  const core::Uuid instance_id = greeting.instance_id;
  const core::Timestamp now = greeting.now.now;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto current =
      co_await lifted(events::current(pool, instance_id, std::nullopt, now, traits.cycle_health()));
  if (!current) {
    co_return std::unexpected(current.error());
  }
  const auto offline = co_await lifted(
      events::unexplained_offline(pool, session_id, instance_id, now, core::offline_kinds(traits)));
  if (!offline) {
    co_return std::unexpected(offline.error());
  }
  const auto separation =
      co_await lifted(events::unreturned_separation(pool, session_id, instance_id, now));
  if (!separation) {
    co_return std::unexpected(separation.error());
  }
  const auto scare = co_await lifted(events::unresolved_scare(pool, session_id, instance_id, now));
  if (!scare) {
    co_return std::unexpected(scare.error());
  }
  const auto date_back =
      co_await lifted(store::repo::activity::returned_from(pool, session_id, now));
  if (!date_back) {
    co_return std::unexpected(date_back.error());
  }

  turn::TurnFacts facts;
  facts.before = co_await scene::before(state, instance_id, std::nullopt, now);
  facts.event_lines.under_way =
      prompt::events_reply_text(*current, compatible, prompt::music_taste(greeting.persona));
  facts.event_lines.just_now =
      prompt::just_now_text(*offline ? &**offline : nullptr, *separation ? &**separation : nullptr,
                            *scare ? &**scare : nullptr, *date_back ? &**date_back : nullptr);
  facts.engine_clothing = prompt::world_clothing(greeting.persona);
  if (!facts.engine_clothing) {
    facts.undress = foreground_undress(*current, compatible, traits.decorum);
  }
  facts.torn = turn::torn_in_fight(traits.setting, current->foreground
                                                       ? std::optional{current->foreground->kind}
                                                       : std::nullopt);
  // She asks neither the director nor the secretary on her own: while the director is on, her
  // message carries the stored place.
  if (state.model_config->scene_director_enabled()) {
    facts.event_lines.last_scene = facts.carried_place();
  }
  co_return facts;
}

// Whether an event's message is `emotional`: a listed kind, while the deployment has the tone on.
bool speaks_emotionally(const AppState& state, const Occasion& occasion) {
  const auto* event = std::get_if<Occasion::Event>(&occasion.value);
  return event != nullptr && state.model_config->tone_emotional_probability() > 0.0 &&
         core::speaks_emotionally(event->kind);
}

// Prompt assembly, the cue last. `greeting` is in the frame that awaits this.
Outcome<Prepared> prepare(const AppState& state, const Greeting& greeting, Rng* rng) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto loaded = co_await lifted(store::repo::affinity::load_or_create(
      state.pool, greeting.session_id, greeting.user_id, greeting.instance_id));
  if (!loaded) {
    co_return std::unexpected(loaded.error());
  }
  core::Affinity affinity = std::move(*loaded);
  affinity.apply_time_decay();
  affinity.refresh_endpoints(state.config->affinity_tuning);
  const std::uint8_t rung = affinity.intimacy_rung();
  const std::uint8_t chem_tier = affinity.chem_tier();
  const bool cold_war = affinity.relationship.cold_war();
  const double chemistry = affinity.chemistry_score();
  const core::PersonaTraits traits = prompt::persona_traits(greeting.persona);
  const core::ConversationSignals signals =
      co_await compute_signals_for_session(state.pool, greeting.session_id, affinity, std::nullopt);

  // The event's text is what her memories are searched with, and its nil id makes the history the
  // newest rows.
  core::DecisionInput input{
      .event =
          {
              .value =
                  core::Event::UserMessage{
                      .content = greeting.recall_query,
                      .message_id = core::Uuid{},
                      .prompt_traits = greeting.prompt_traits,
                      .audit = greeting.audit,
                      .tier = greeting.tier,
                      .memory_scope = greeting.memory_scope,
                      .affinity_scope = greeting.affinity_scope,
                  },
          },
      .affinity = std::move(affinity),
      .persona = greeting.persona,
      .signals = signals,
  };
  // The pair as what the user starts reads it, which undresses her in the event under way; the
  // gate of the `erotic` tone reads the scope alone.
  const bool compatible = core::pair_read(greeting.affinity_scope, chemistry).compatible;
  const auto facts = co_await facts_of(state, greeting, traits, compatible);
  if (!facts) {
    co_return std::unexpected(facts.error());
  }

  Prepared out{
      .request = llm::openrouter::ChatRequest(),
      .plan = plan_of(greeting.occasion),
      .injected_tags = {},
      .tone = std::nullopt,
      .chemistry = chemistry,
      .before = facts->before,
      .last_scene = facts->event_lines.last_scene,
  };
  if (speaks_emotionally(state, greeting.occasion)) {
    out.tone = Tone::Emotional;
  }
  if (greeting.occasion.erotic_moment()) {
    const auto p = core::fixed_erotic_probability({
        .key = state.model_config->tone_erotic_probability(),
        .compatible = core::romance_compatible(greeting.affinity_scope),
        .cold_war = cold_war,
        .is_virgin = traits.is_virgin,
        .chem_tier = chem_tier,
    });
    if (p && core::won(*p, gen_f64(*rng))) {
      out.tone = Tone::Erotic;
    } else if (p && !out.tone) {
      out.tone = Tone::Default;
    }
  }

  ReplyRequest built;
  if (out.tone == Tone::Erotic || out.tone == Tone::Emotional) {
    built = co_await build_emotional_system_request(state, std::move(input), out.plan,
                                                    greeting.user_id, greeting.instance_id,
                                                    greeting.now, *facts, *out.tone);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  } else {
    auto request = co_await build_reply_request_with(
        state, std::move(input), out.plan, greeting.session_id, greeting.user_id,
        greeting.instance_id, core::Uuid{}, greeting.now, false, *facts, true);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    if (!request) {
      co_return std::unexpected(request.error());
    }
    built = std::move(*request);
  }
  out.request = std::move(built.request);
  out.injected_tags = std::move(built.injected_tags);
  out.request.messages.push_back({
      .role = "user",
      .content = greeting.occasion.cue(rung, traits, greeting.persona.genome.tip_personality),
  });
  co_return out;
}

// Her picture: its composed prompt and aspect ratio, and the row's `metadata.image`.
struct Picture {
  std::string composed_prompt;
  std::optional<std::string> aspect_ratio;
  core::Value marker;
};

// The picture of an event's message, composed from what she just said: the recent scene ends with
// her message, and no user message asked for it. The event is not stored yet, so its kind counts as
// starting. Every read fails open. The references are to the frame that awaits this.
asio::awaitable<Picture> compose_picture(const AppState& state, const Greeting& greeting,
                                         const Prepared& prepared, const Occasion::Event& event,
                                         std::string_view content, Rng* rng) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto effects = co_await handlers::load_effects(state.pool, greeting.session_id, std::nullopt);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!effects) {
    log::warn(kTarget,
              std::format("proactive message: lingering effects read failed: {} session_id={}",
                          store::to_string(effects.error()), greeting.session_id.to_string()));
    effects = std::vector<core::ActiveEffect>{};
  }
  const core::PairRead pair = core::pair_read(greeting.affinity_scope, prepared.chemistry);
  std::string scene = co_await recent_scene(state.pool, greeting.session_id, pair.compatible);
  scene += std::format("{}AI: {}", scene.empty() ? "" : "\n", content);

  const core::PersonaTraits traits = prompt::persona_traits(greeting.persona);
  PictureState shown = co_await state_for_picture(
      state.pool, greeting.instance_id, std::nullopt, greeting.now.now, event.kind,
      traits.cycle_health(), prompt::WaterWear::of(greeting.persona, pair, *rng));
  if (prompt::world_clothing(greeting.persona)) {
    shown = shown.clothes_free();
  }

  turn::TurnFacts facts;
  facts.now = greeting.now;
  facts.before = prepared.before;
  facts.event_lines.last_scene = prepared.last_scene;
  facts.doing = std::move(shown.state);
  facts.body_state = prompt::body_state(*effects);
  facts.engine_clothing = std::move(shown.clothing_override);
  facts.inherited = std::move(shown.wear);
  facts.undress = shown.undress;
  facts.torn = turn::torn_in_fight(traits.setting, shown.foreground);
  DelegatedImagePrompt image =
      co_await build_delegated_image_prompt(state, PictureAsk{
                                                       .persona = greeting.persona,
                                                       .plan = prepared.plan,
                                                       .image = event.image,
                                                       .scene = std::move(scene),
                                                       .user_id = greeting.user_id,
                                                       .session_id = greeting.session_id,
                                                       .source = EVENT_SOURCE,
                                                       .facts = std::move(facts),
                                                   });
  co_return Picture{
      .composed_prompt = image.composed_prompt,
      .aspect_ratio = image.aspect_ratio,
      .marker = build_delegated_image_marker(image.marker(core::ImageRef::Face)),
  };
}

// The keys of the row's metadata that say why she spoke.
struct WriteOccasion {
  core::Value& metadata;

  void operator()(const Occasion::Holiday& why) const {
    metadata["local_date"] = why.local_date.to_string();
    metadata["holidays"] = why.holidays;
  }
  void operator()(const Occasion::Birthday& why) const {
    metadata["local_date"] = why.local_date.to_string();
  }
  void operator()(const Occasion::FirstMeet& why) const { metadata["open_key"] = why.open_key; }
  void operator()(const Occasion::Returning& why) const {
    metadata["open_key"] = why.open_key;
    metadata["gap_days"] = why.gap_days;
  }
  void operator()(const Occasion::JustOpened& why) const { metadata["open_key"] = why.open_key; }
  void operator()(const Occasion::CheckIn& why) const { metadata["open_key"] = why.open_key; }
  void operator()(const Occasion::Event& why) const {
    if (why.outfit) {
      metadata["outfit"] = *why.outfit;
    }
  }
  void operator()(const Occasion::LifeChoice& /*why*/) const {}
  void operator()(const Occasion::ColdWar& /*why*/) const {}
};

core::Value metadata_of(const Greeting& greeting, const Prepared& prepared) {
  core::Value metadata = greeting.metadata;
  metadata["proactive"] = std::string(greeting.occasion.name());
  std::visit(WriteOccasion{metadata}, greeting.occasion.value);
  metadata["prompt_traits"] = prepared.injected_tags;
  if (prepared.tone) {
    metadata["tone"] = std::string(core::as_str(*prepared.tone));
  }
  metadata["memory_scope"] = core::Value(core::Json(greeting.memory_scope));
  metadata["affinity_scope"] = core::Value(core::Json(greeting.affinity_scope));
  if (greeting.tier) {
    metadata["tier"] = *greeting.tier;
  }
  return metadata;
}

// Her event and the message that tells it.
Outcome<std::optional<chat::ChatMessage>>
insert_event(const AppState& state, const Greeting& greeting, const Occasion::Event& event,
             core::Timestamp at, chat::ProactiveInsert row) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto inserted = co_await lifted(events::insert(state.pool,
                                                 {
                                                     .instance_id = greeting.instance_id,
                                                     .session_id = greeting.session_id,
                                                     .event_key = event.event_key,
                                                     .kind = event.kind,
                                                     .started_at = at,
                                                     .ends_at = at + event.lasts,
                                                 },
                                                 std::move(row)));
  if (!inserted) {
    co_return std::unexpected(inserted.error());
  }
  co_return *inserted ? std::move((*inserted)->message) : std::nullopt;
}

// Her ask and its choice row, in one transaction.
Outcome<std::optional<chat::ChatMessage>> insert_ask(const AppState& state,
                                                     const Greeting& greeting,
                                                     LifeChoiceCue::Ask ask,
                                                     chat::ProactiveInsert row) {
  const core::Uuid id = row.id;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto asked = co_await lifted(store::repo::life_choices::insert_ask(
      state.pool, greeting.session_id, ask.kind, std::nullopt, ask.anchor_seen, std::move(row)));
  if (!asked) {
    co_return std::unexpected(asked.error());
  }
  if (!*asked) {
    co_return std::nullopt;
  }
  co_return co_await lifted(chat::message_by_id_in_session(state.pool, greeting.session_id, id));
}

// Writes the row as its occasion is written; none when it yielded.
Outcome<std::optional<chat::ChatMessage>> insert_row(const AppState& state,
                                                     const Greeting& greeting, core::Timestamp at,
                                                     chat::ProactiveInsert row) {
  const auto& why = greeting.occasion.value;
  if (std::holds_alternative<Occasion::Holiday>(why) ||
      std::holds_alternative<Occasion::Birthday>(why)) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_return co_await lifted(chat::insert_proactive_message(state.pool, greeting.session_id,
                                                             greeting.since, std::move(row)));
  }
  if (const auto* event = std::get_if<Occasion::Event>(&why)) {
    co_return co_await insert_event(state, greeting, *event, at, std::move(row));
  }
  if (const auto* choice = std::get_if<Occasion::LifeChoice>(&why)) {
    if (const auto* ask = std::get_if<LifeChoiceCue::Ask>(&choice->cue.value)) {
      co_return co_await insert_ask(state, greeting, *ask, std::move(row));
    }
  }
  co_return co_await lifted(
      chat::insert_open_message(state.pool, greeting.session_id, greeting.since, std::move(row)));
}

struct Stored {
  // None when the insert yielded.
  std::optional<chat::ChatMessage> row;
  // Of an event that carries one.
  std::optional<Picture> picture;
};

// What a model said, as it is stored.
struct Said {
  core::Uuid id;
  std::string content;
  std::optional<std::string> generation_id;
  // Of the models given up on before.
  std::vector<AttemptFailure> failures;
};

// Stores `said` with everything that goes with it: an event's picture and row, an ask's choice.
// The references are to the frame that awaits this.
Outcome<Stored> store_message(const AppState& state, const Greeting& greeting,
                              const Prepared& prepared, const Said& said, Rng* rng) {
  Stored out;
  core::Value metadata = metadata_of(greeting, prepared);
  const auto* event = std::get_if<Occasion::Event>(&greeting.occasion.value);
  if (event != nullptr && event->image) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    out.picture = co_await compose_picture(state, greeting, prepared, *event, said.content, rng);
    metadata["image"] = out.picture->marker;
  }
  const SplitFailures split = split_failures(said.failures);
  // An event begins when its message is written, not when the request did.
  auto row = co_await insert_row(state, greeting, core::utc_now(),
                                 chat::ProactiveInsert{
                                     .id = said.id,
                                     .content = said.content,
                                     .generation_id = said.generation_id,
                                     .metadata = std::move(metadata),
                                     .llm_attempts = column_of(split.llm_attempts),
                                     .gateway_errors = column_of(split.gateway_errors),
                                 });
  if (!row) {
    co_return std::unexpected(row.error());
  }
  out.row = std::move(*row);
  co_return out;
}

// The row another call for the same local date or key wrote, when this one's insert yielded to it.
Outcome<std::optional<chat::ChatMessage>> winner(const AppState& state, const Greeting& greeting) {
  core::Value keys = core::Value::object();
  std::visit(WriteOccasion{keys}, greeting.occasion.value);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it.
  if (keys.contains("local_date")) {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_return co_await lifted(chat::proactive_greeting_on(state.pool, greeting.session_id,
                                                          keys["local_date"].get<std::string>()));
  }
  if (keys.contains("open_key")) {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_return co_await lifted(
        chat::open_message(state.pool, greeting.session_id, keys["open_key"].get<std::string>()));
  }
  co_return std::nullopt;
}

// `session_id` and `occasion` as a log line ends with them.
std::string fields_of(const Greeting& greeting) {
  return std::format("session_id={} occasion={}", greeting.session_id.to_string(),
                     core::json::debug_str(greeting.occasion.name()));
}

ProtocolFrame error_frame(StreamErrorCode code, bool retryable, std::string message,
                          std::string user_message) {
  return ProtocolFrame::Error{
      .code = code,
      .retryable = retryable,
      .message = std::move(message),
      .user_message = std::move(user_message),
  };
}

// The `error` of a stream none of whose models served, or whose last one failed after some of her
// text was sent.
ProtocolFrame model_error(const std::vector<AttemptFailure>& failures, std::string message,
                          std::optional<bool> fixed_retryable) {
  ProtocolFrame frame = chain_failed(failures);
  auto& error = std::get<ProtocolFrame::Error>(frame.value);
  error.message = std::move(message);
  error.retryable = fixed_retryable.value_or(error.retryable);
  if (error.code == StreamErrorCode::Internal) {
    error.user_message = "服务出现问题，请稍后再试";
  }
  return frame;
}

// `internal error`, for what failed inside the engine.
ProtocolFrame engine_error(std::optional<bool> fixed_retryable) {
  ProtocolFrame frame = internal_error("internal error");
  std::get<ProtocolFrame::Error>(frame.value).retryable = fixed_retryable.value_or(false);
  return frame;
}

AttemptFailure timed_out(const std::string& model, GatewayKind kind) {
  return {
      .value =
          GatewayError{
              .task = std::string(handlers::CHAT_TASK),
              .model = model,
              .kind = kind,
              .message = "stream timeout",
          },
  };
}

// Her text on its way out. `meta` waits for the first character that is not white space.
class Bubble {
public:
  Bubble(const FrameSink& sink, std::string message_id) : sink_(sink), id_(std::move(message_id)) {}

  // `model` is what `meta` names, when this text is the first to go out.
  void send(std::string_view text, const std::optional<std::string>& model) {
    held_ += text;
    if (held_.empty()) {
      return;
    }
    if (!opened_) {
      if (core::trim(std::string_view(held_)).empty()) {
        return;
      }
      opened_ = true;
      sink_(ProtocolFrame::Meta{
          .message_id = id_,
          .action_type = FrameActionType::Proactive,
          .model = model,
      });
    }
    sink_(ProtocolFrame::Delta{.message_id = id_, .content = std::exchange(held_, {})});
  }

  // What a model given up on left unsent.
  void drop() { held_.clear(); }

  [[nodiscard]] bool opened() const { return opened_; }

private:
  // The stream's own, which outlives this.
  // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
  const FrameSink& sink_;
  std::string id_;
  std::string held_;
  bool opened_ = false;
};

// What one model's stream gave.
struct Hop {
  std::string text;
  std::optional<llm::openrouter::UsageBlock> usage;
  std::optional<std::string> generation_id;
  std::optional<std::string> served_model;
  // Why it was given up on; none for a stream that came to its end.
  std::optional<AttemptFailure> failure;
};

// Streams `slug`'s answer to `request` into `bubble`. The references are to the frame that awaits
// this.
asio::awaitable<Hop> run_hop(const AppState& state, const llm::openrouter::ChatRequest& request,
                             const byok::ChatHop& hop, const std::optional<std::string>& shown,
                             Bubble& bubble) {
  Hop out;
  llm::stream_scrub::StreamScrubber scrubber(*state.output_regex,
                                             llm::provider::bare_model_id(hop.slug));
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto opened = co_await timeout<std::expected<DeltaStream, llm::LlmError>>(
      STREAM_OPEN_TIMEOUT, state.openrouter->execute_stream_as(request, hop.slug));
  if (!opened) {
    out.failure = timed_out(hop.audit, GatewayKind::OpenTimeout);
    co_return out;
  }
  if (!*opened) {
    const llm::LlmError& error = opened->error();
    log::warn(kTarget,
              std::format("proactive stream: upstream open err: {}", llm::error::to_string(error)));
    out.failure = AttemptFailure::from_llm_error(handlers::CHAT_TASK, hop.audit, error);
    co_return out;
  }
  DeltaStream stream = std::move(**opened);
  const Clock::time_point deadline = Clock::now() + STREAM_TOTAL_TIMEOUT;
  while (true) {
    auto polled = co_await timeout<std::optional<std::expected<DeltaChunk, llm::LlmError>>>(
        deadline - Clock::now(), stream.next());
    if (!polled) {
      out.failure = timed_out(hop.audit, GatewayKind::TotalTimeout);
      co_return out;
    }
    std::optional<std::expected<DeltaChunk, llm::LlmError>>& item = *polled;
    if (!item) {
      break;
    }
    if (!*item) {
      const llm::LlmError& error = item->error();
      log::warn(kTarget, std::format("proactive stream: upstream chunk err: {}",
                                     llm::error::to_string(error)));
      out.failure = AttemptFailure::from_llm_error(handlers::CHAT_TASK, hop.audit, error);
      co_return out;
    }
    DeltaChunk chunk = std::move(**item);
    if (chunk.content) {
      out.text += *chunk.content;
      bubble.send(scrubber.push(*chunk.content), shown);
    }
    if (chunk.usage) {
      out.usage = chunk.usage;
    }
    if (chunk.generation_id) {
      out.generation_id = std::move(chunk.generation_id);
    }
    if (chunk.model) {
      out.served_model = std::move(chunk.model);
    }
  }
  if (!llm::byte_bpe::looks_byte_garbled(out.text)) {
    bubble.send(scrubber.finish(), shown);
  }
  co_return out;
}

ProtocolFrame done_frame(const chat::ChatMessage& row, std::optional<core::Value> usage,
                         std::optional<std::string> generation_id) {
  return ProtocolFrame::ProactiveDone{
      .message_id = ulid_string(row.id),
      .truncated = false,
      .usage = std::move(usage),
      .generation_id = std::move(generation_id),
      .sent_at = row.sent_at,
      .occasion = routes::GreetingDto::from_message(row).occasion,
  };
}

} // namespace

Outcome<std::optional<chat::ChatMessage>> greet(AppState state, Greeting greeting, Rng* rng) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto prepared = co_await prepare(state, greeting, rng);
  if (!prepared) {
    co_return std::unexpected(prepared.error());
  }
  const std::string task(handlers::CHAT_TASK);
  auto response = co_await state.openrouter->execute(prepared->request);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!response) {
    const llm::LlmError& error = response.error();
    log::warn(kTarget, std::format("proactive message: companion call failed: {} {}",
                                   llm::error::to_string(error), fields_of(greeting)));
    const auto* chain = std::get_if<llm::LlmError::Chain>(&error.value);
    co_return std::unexpected(AppError::upstream(
        chain != nullptr && !chain->failures.empty()
            ? chain->failures.back()
            : AttemptFailure::from_llm_error(task, prepared->request.model, error)));
  }
  std::optional<std::string> generation_id =
      co_await record_generation(state.pool, GenerationRecord{
                                                 .task = task,
                                                 .session_id = greeting.session_id,
                                                 .generation_id = response->generation_id,
                                                 .model = response->model,
                                                 .served_model = response->model,
                                                 .usage = response->usage,
                                             });
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  const auto stripped = llm::model_config::apply_output_regex(
      *state.output_regex, llm::provider::bare_model_id(response->served_hop.value_or("")),
      response->reply);
  Said said{
      .id = new_ulid(),
      .content = std::string(core::trim(std::string_view(stripped.cleaned))),
      .generation_id = std::move(generation_id),
      .failures = std::move(response->failures),
  };
  if (said.content.empty()) {
    log::warn(kTarget, std::format("proactive message: blank reply, nothing written {}",
                                   fields_of(greeting)));
    co_return std::nullopt;
  }
  auto stored = co_await store_message(state, greeting, *prepared, said, rng);
  if (!stored) {
    co_return std::unexpected(stored.error());
  }
  if (stored->row) {
    co_return std::move(stored->row);
  }
  co_return co_await winner(state, greeting);
}

asio::awaitable<void> greet_stream(AppState state, Greeting greeting,
                                   std::optional<bool> fixed_retryable, FrameSink sink, Rng* rng) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto prepared = co_await prepare(state, greeting, rng);
  if (!prepared) {
    log::warn(kTarget, std::format("proactive stream: prepare failed: {} session_id={}",
                                   to_string(prepared.error()), greeting.session_id.to_string()));
    sink(engine_error(fixed_retryable));
    co_return;
  }
  Said said;
  said.id = greeting.message_id ? *greeting.message_id : new_ulid();
  const std::string message_id = ulid_string(said.id);
  const auto display = state.model_config->display_override(handlers::CHAT_TASK);
  const std::vector<byok::ChatHop> chain = byok::reply_chain(prepared->request, nullptr);
  Bubble bubble(sink, message_id);

  Hop served;
  std::size_t index = 0;
  for (; index < chain.size(); ++index) {
    const byok::ChatHop& hop = chain[index];
    const std::string bare_model = llm::provider::bare_model_id(hop.slug);
    const std::optional<std::string> shown = display ? display->display(bare_model) : std::nullopt;
    served = co_await run_hop(state, prepared->request, hop, shown, bubble);
    // Undecoded byte-level BPE is a failed hop, as in `execute`.
    const bool garbled = !served.failure && llm::byte_bpe::looks_byte_garbled(served.text);
    if (garbled) {
      log::error(kTarget,
                 std::format("proactive stream: byte-BPE garbled completion model={}", hop.audit));
    }
    if (!served.failure && !garbled) {
      break;
    }
    if (served.failure) {
      said.failures.push_back(std::move(*served.failure));
    }
    if (bubble.opened()) {
      // Some of her text has gone out: no other model may take over.
      sink(model_error(garbled ? std::vector<AttemptFailure>{} : said.failures,
                       "generation failed mid-reply", fixed_retryable));
      co_return;
    }
    bubble.drop();
  }
  if (index == chain.size()) {
    log::warn(kTarget,
              std::format("proactive stream: companion chain exhausted {}", fields_of(greeting)));
    sink(model_error(said.failures, "all models failed", fixed_retryable));
    co_return;
  }

  std::optional<core::Value> usage;
  if (served.usage) {
    usage = core::Value(core::Json(*served.usage));
  }
  said.generation_id =
      co_await record_generation(state.pool, GenerationRecord{
                                                 .task = std::string(handlers::CHAT_TASK),
                                                 .session_id = greeting.session_id,
                                                 .generation_id = served.generation_id,
                                                 .model = chain[index].audit,
                                                 .served_model = served.served_model,
                                                 .usage = usage,
                                             });
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  SplitFailures split = split_failures(said.failures);
  const ProtocolFrame last = ProtocolFrame::Final{
      .prompt_injected = prepared->injected_tags,
      .tier = greeting.tier,
      .retries_chat = static_cast<std::uint32_t>(index),
      .llm_attempts = std::move(split.llm_attempts),
      .gateway_errors = std::move(split.gateway_errors),
  };
  const auto stripped = llm::model_config::apply_output_regex(
      *state.output_regex, llm::provider::bare_model_id(chain[index].slug), served.text);
  said.content = std::string(core::trim(std::string_view(stripped.cleaned)));
  if (said.content.empty()) {
    log::warn(kTarget, std::format("proactive stream: blank reply, nothing written {}",
                                   fields_of(greeting)));
    sink(last);
    co_return;
  }

  auto stored = co_await store_message(state, greeting, *prepared, said, rng);
  if (!stored) {
    log::warn(kTarget, std::format("proactive stream: store failed: {} session_id={}",
                                   to_string(stored.error()), greeting.session_id.to_string()));
    sink(engine_error(fixed_retryable));
    co_return;
  }
  if (!stored->row) {
    sink(error_frame(StreamErrorCode::Superseded, false, "a newer message landed first",
                     "已有更新的消息"));
    co_return;
  }
  sink(done_frame(*stored->row,
                  filter_usage_keys(std::move(usage), state.config->openrouter_usage_hidden_keys),
                  said.generation_id));
  if (stored->picture) {
    sink(build_image_request_frame(message_id, stored->picture->composed_prompt,
                                   core::ImageRef::Face, stored->picture->aspect_ratio));
  }
  sink(last);
}

std::vector<ProtocolFrame> replay_frames(const chat::ChatMessage& message,
                                         std::optional<ProtocolFrame> image_request) {
  const std::string message_id = ulid_string(message.id);
  std::vector<ProtocolFrame> frames{
      ProtocolFrame::Meta{.message_id = message_id, .action_type = FrameActionType::Proactive},
      ProtocolFrame::Delta{.message_id = message_id, .content = message.content},
      done_frame(message, std::nullopt, message.generation_id),
  };
  if (image_request) {
    frames.push_back(std::move(*image_request));
  }
  ProtocolFrame::Final last;
  if (message.metadata && message.metadata->is_object()) {
    const core::Value& metadata = *message.metadata;
    const auto traits = metadata.find("prompt_traits");
    if (traits != metadata.end() && traits->is_array() &&
        std::ranges::all_of(*traits, [](const core::Value& tag) { return tag.is_string(); })) {
      last.prompt_injected = traits->get<std::vector<std::string>>();
    }
    const auto tier = metadata.find("tier");
    if (tier != metadata.end() && tier->is_string()) {
      last.tier = tier->get<std::string>();
    }
  }
  frames.emplace_back(std::move(last));
  return frames;
}

ProtocolFrame bare_final(std::optional<std::string> tier) {
  return ProtocolFrame::Final{.tier = std::move(tier)};
}

} // namespace eros::server::pipeline::proactive
