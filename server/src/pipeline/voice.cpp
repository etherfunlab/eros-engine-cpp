// SPDX-License-Identifier: MIT
#include "pipeline/voice.hpp"

#include "app_state.hpp"
#include "cancelled.hpp"
#include "log.hpp"
#include "pipeline/burst.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/handlers.hpp"
#include "pipeline/relationship_line.hpp"
#include "pipeline/signals.hpp"
#include "pipeline/stream.hpp"
#include "prompt/memory_hygiene.hpp"
#include "prompt/prompt.hpp"
#include "task.hpp"
#include "timeout.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/effects.hpp"
#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/arc.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/human_insight.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::pipeline {

namespace asio = boost::asio;

namespace {

namespace repo = store::repo;
namespace chat = store::repo::chat;
using llm::failure::AttemptFailure;
using llm::failure::GatewayError;
using llm::failure::GatewayKind;
using llm::openrouter::ChatRequest;
using llm::openrouter::DeltaChunk;
using llm::openrouter::DeltaStream;
using log::kTarget;
using Clock = std::chrono::steady_clock;

constexpr std::string_view TASK = "chat_voice";
constexpr std::string_view VOICE_BOOTSTRAP_KEY = "voice_bootstrap";

template <class T> using Read = std::expected<T, store::Error>;

template <class T> core::Json or_null(const std::optional<T>& value) {
  return value ? core::Json(*value) : core::Json(nullptr);
}

std::optional<std::string_view> spoken(const std::optional<std::string>& text) {
  if (!text || core::trim(*text).empty()) {
    return std::nullopt;
  }
  return core::trim(*text);
}

// Waits for `task` and puts what it gives into `out`, which outlives it: one arm of a `join`.
template <class T> asio::awaitable<void> into(std::optional<T>* out, asio::awaitable<T> task) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  T value = co_await std::move(task);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  out->emplace(std::move(value));
}

// ── The snapshot's parts ─────────────────────────────────────────────────────────────────────

asio::awaitable<Read<std::vector<std::string>>>
load_bootstrap_insights(store::Pool pool, core::Uuid user_id, core::InsightMode mode) {
  if (mode == core::InsightMode::Off) {
    co_return std::vector<std::string>{};
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto row = co_await repo::human_insight::load(pool, user_id);
  if (!row) {
    co_return std::unexpected(row.error());
  }
  if (!*row) {
    co_return std::vector<std::string>{};
  }
  co_return handlers::human_insights_to_bullets(**row, mode);
}

struct PrevCall {
  std::optional<std::string> text;
  std::optional<core::Uuid> session_id;
};

asio::awaitable<Read<PrevCall>> load_bootstrap_prev_call(store::Pool pool, core::Uuid user_id,
                                                         core::Uuid instance_id,
                                                         core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto sibling =
      co_await chat::latest_sibling_voice_session(pool, user_id, instance_id, session_id);
  if (!sibling) {
    co_return std::unexpected(sibling.error());
  }
  if (!*sibling) {
    co_return PrevCall{};
  }
  const core::Uuid id = (*sibling)->id;
  const auto rows = co_await chat::history_slim(pool, id, VOICE_HISTORY_WINDOW, 0);
  if (!rows) {
    co_return std::unexpected(rows.error());
  }
  co_return PrevCall{.text = render_prev_call(*rows), .session_id = id};
}

asio::awaitable<Read<std::vector<core::ActiveEffect>>>
load_bootstrap_effects(store::Pool pool, core::Uuid user_id, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto affinity = co_await repo::affinity::load_latest_for_pair(pool, user_id, instance_id);
  if (!affinity) {
    co_return std::unexpected(affinity.error());
  }
  if (!*affinity) {
    co_return std::vector<core::ActiveEffect>{};
  }
  co_return co_await handlers::load_effects(pool, (*affinity)->session_id, std::nullopt);
}

asio::awaitable<Read<std::optional<core::Needs>>>
load_bootstrap_needs(store::Pool pool, core::Uuid instance_id, bool enabled) {
  if (!enabled) {
    co_return std::optional<core::Needs>{};
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto habits = co_await handlers::load_habits(pool, instance_id);
  if (!habits) {
    co_return std::unexpected(habits.error());
  }
  co_return co_await handlers::load_needs(pool, instance_id, std::nullopt, core::utc_now(),
                                          *habits);
}

asio::awaitable<Read<std::optional<std::string>>>
load_bootstrap_story(store::Pool pool, core::Uuid instance_id, bool relationship_on) {
  if (!relationship_on) {
    co_return std::optional<std::string>{};
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto row = co_await repo::arc::load(pool, instance_id);
  if (!row) {
    co_return std::unexpected(row.error());
  }
  if (!*row) {
    co_return std::optional<std::string>{};
  }
  co_return story_from_arc((*row)->opening, (*row)->arc);
}

struct Assembled {
  VoiceBootstrap snapshot;
  // Every part was read. A snapshot that lacks one serves its turn and is not stored, so that the
  // next turn tries again.
  bool complete = true;
};

// What `part` holds; without it nothing, after a warning, and the snapshot is not complete.
template <class T>
T part_or_none(std::optional<Read<T>> part, std::string_view what, bool& complete) {
  // `into` has filled it.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  Read<T>& read = part.value();
  if (read) {
    return std::move(*read);
  }
  log::warn(kTarget, std::format("voice: bootstrap {} read failed error={}", what,
                                 store::to_string(read.error())));
  complete = false;
  return {};
}

asio::awaitable<Assembled> assemble_bootstrap(AppState state, VoiceTurn turn) {
  const auto [insight_mode, x_on, relationship_on] = core::resolve(turn.memory_scope);
  std::optional<Read<std::vector<std::string>>> insights;
  std::optional<Read<PrevCall>> prev_call;
  std::optional<Read<std::vector<core::ActiveEffect>>> effects;
  std::optional<Read<std::optional<core::Needs>>> needs;
  std::optional<Read<std::optional<std::string>>> story;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await join(
      join(into(&insights, load_bootstrap_insights(state.pool, turn.user_id, insight_mode)),
           into(&prev_call, load_bootstrap_prev_call(state.pool, turn.user_id, turn.instance_id,
                                                     turn.session_id))),
      join(
          into(&effects, load_bootstrap_effects(state.pool, turn.user_id, turn.instance_id)),
          join(into(&needs, load_bootstrap_needs(state.pool, turn.instance_id,
                                                 state.model_config->pde_enabled())),
               into(&story, load_bootstrap_story(state.pool, turn.instance_id, relationship_on)))));
  Assembled out;
  VoiceBootstrap& snapshot = out.snapshot;
  snapshot.insights = part_or_none(std::move(insights), "insights", out.complete);
  PrevCall before = part_or_none(std::move(prev_call), "prev-call", out.complete);
  snapshot.prev_call = std::move(before.text);
  snapshot.prev_session_id = before.session_id;
  snapshot.effects = part_or_none(std::move(effects), "effects", out.complete);
  snapshot.needs = part_or_none(std::move(needs), "needs", out.complete);
  snapshot.story = part_or_none(std::move(story), "story", out.complete);
  snapshot.created_at = core::utc_now();
  co_return out;
}

// `serde_json::from_value::<VoiceBootstrap>`.
std::expected<VoiceBootstrap, std::string> read_snapshot(const core::Value& stored) {
  try {
    return core::Json(stored).get<VoiceBootstrap>();
  } catch (const core::Json::exception& e) {
    return std::unexpected(e.what());
  }
}

// `reload_bootstrap_winner`: the snapshot another turn stored first; none, after a warning, when it
// cannot be had.
asio::awaitable<std::optional<VoiceBootstrap>> reload_bootstrap_winner(store::Pool pool,
                                                                       core::Uuid session_id) {
  const auto falls_back = [&session_id](std::string_view why, const std::string& error = "") {
    log::warn(kTarget, std::format("voice: bootstrap race reload — {}; falling back to in-memory "
                                   "copy session_id={}{}",
                                   why, session_id.to_string(), error));
  };
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto session = co_await chat::get_session(pool, session_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!session) {
    falls_back("session query failed", " error=" + store::to_string(session.error()));
    co_return std::nullopt;
  }
  if (!*session) {
    falls_back("session vanished");
    co_return std::nullopt;
  }
  const core::Value* marker = core::detail::find_field((*session)->metadata, VOICE_BOOTSTRAP_KEY);
  if (marker == nullptr) {
    falls_back("marker missing after a lost write race");
    co_return std::nullopt;
  }
  auto winner = read_snapshot(*marker);
  if (!winner) {
    falls_back("winner's stored snapshot unreadable", " error=" + winner.error());
    co_return std::nullopt;
  }
  co_return std::move(*winner);
}

// Stores what the first turn read, and gives the snapshot the turn is to use: when another turn has
// stored one meanwhile, that one, as a call has a single snapshot.
asio::awaitable<VoiceBootstrap> settle_bootstrap(store::Pool pool, core::Uuid session_id,
                                                 Assembled assembled) {
  if (!assembled.complete) {
    log::warn(kTarget, std::format("voice: bootstrap assembly incomplete — injecting what loaded, "
                                   "marker left unwritten (next turn retries) session_id={}",
                                   session_id.to_string()));
    co_return std::move(assembled.snapshot);
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto stored = co_await chat::set_voice_bootstrap(
      pool, session_id, core::Value(core::Json(assembled.snapshot)));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!stored) {
    log::warn(kTarget,
              std::format("voice: bootstrap snapshot write failed; using in-memory copy error={}",
                          store::to_string(stored.error())));
  } else if (*stored == 0) {
    log::debug(kTarget, std::format("voice: bootstrap write race lost — reloading winner's stored "
                                    "snapshot session_id={}",
                                    session_id.to_string()));
    if (auto winner = co_await reload_bootstrap_winner(pool, session_id)) {
      co_return std::move(*winner);
    }
  }
  co_return std::move(assembled.snapshot);
}

// ── The turn ─────────────────────────────────────────────────────────────────────────────────

using Recall = std::pair<handlers::Recalled, std::optional<std::vector<float>>>;

// The rows up to the turn's own, or, when the session has not got that row, the newest.
asio::awaitable<Read<std::vector<chat::ChatMessage>>>
load_history(store::Pool pool, core::Uuid session_id, core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto rows = co_await chat::history_up_to(pool, session_id, user_message_id, VOICE_HISTORY_WINDOW);
  if (rows && rows->empty()) {
    rows = co_await chat::history(pool, session_id, VOICE_HISTORY_WINDOW, 0);
  }
  co_return rows;
}

// What a turn reads before it asks a model, all at the same time.
struct Reads {
  std::optional<Read<std::optional<core::CompanionPersona>>> persona;
  // The freshest row of the pair. A voice session has none of its own.
  std::optional<Read<std::optional<core::Affinity>>> affinity;
  std::optional<Read<std::vector<chat::ChatMessage>>> history;
  // None when the call has a snapshot.
  std::optional<Assembled> assembled;
  // None when the turn recalls nothing; the inner one is none when it took too long.
  std::optional<std::optional<Recall>> recalled;
};

asio::awaitable<void> read_all(AppState state, VoiceTurn turn, bool assemble, bool recall,
                               Reads* out) {
  const auto [insight_mode, x_on, y_on] = core::resolve(turn.memory_scope);
  auto all = join(
      into(&out->persona, repo::persona::load_companion(state.pool, turn.instance_id)),
      join(into(&out->affinity,
                repo::affinity::load_latest_for_pair(state.pool, turn.user_id, turn.instance_id)),
           into(&out->history, load_history(state.pool, turn.session_id, turn.user_message_id))));
  if (assemble) {
    all = join(std::move(all), into(&out->assembled, assemble_bootstrap(state, turn)));
  }
  if (recall) {
    all = join(std::move(all),
               into(&out->recalled,
                    timeout(turn.recall_budget,
                            handlers::recall_memory(state, turn.user_id, turn.instance_id,
                                                    turn.content, x_on, y_on, VOICE_RECALL_TIER))));
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await std::move(all);
}

// What one model made of the turn.
struct Hop {
  std::string text;
  std::optional<llm::openrouter::UsageBlock> usage;
  std::optional<std::string> generation_id;
  std::optional<std::string> served_model;
  bool truncated = false;
  std::optional<AttemptFailure> failure;

  void fail(AttemptFailure why) {
    truncated = true;
    failure = std::move(why);
  }
};

AttemptFailure timed_out(const std::string& model, GatewayKind kind, std::string message) {
  return {
      .value =
          GatewayError{
              .task = std::string(TASK),
              .model = model,
              .kind = kind,
              .message = std::move(message),
          },
  };
}

// Streams the answer of `model` to `sink`.
asio::awaitable<Hop> run_hop(AppState state, ChatRequest req, std::string model,
                             std::string message_id, FrameSink sink) {
  Hop out;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto opened = co_await timeout<std::expected<DeltaStream, llm::LlmError>>(
      STREAM_OPEN_TIMEOUT, state.openrouter->execute_stream_as(std::move(req), model));
  if (!opened) {
    log::warn(kTarget, std::format("voice: open timeout ({}s) model={}",
                                   STREAM_OPEN_TIMEOUT.count(), model));
    out.fail(timed_out(model, GatewayKind::OpenTimeout,
                       std::format("voice open timeout after {}s", STREAM_OPEN_TIMEOUT.count())));
    co_return out;
  }
  if (!*opened) {
    log::warn(kTarget, std::format("voice: open stream failed model={} error={}", model,
                                   to_string(opened->error())));
    out.fail(AttemptFailure::from_llm_error(TASK, model, opened->error()));
    co_return out;
  }
  DeltaStream stream = std::move(**opened);
  const Clock::time_point deadline = Clock::now() + STREAM_TOTAL_TIMEOUT;
  while (true) {
    auto polled = co_await timeout<std::optional<std::expected<DeltaChunk, llm::LlmError>>>(
        deadline - Clock::now(), stream.next());
    if (!polled) {
      log::warn(kTarget, std::format("voice: total timeout ({}s) model={}",
                                     STREAM_TOTAL_TIMEOUT.count(), model));
      out.fail(
          timed_out(model, GatewayKind::TotalTimeout,
                    std::format("voice total timeout after {}s", STREAM_TOTAL_TIMEOUT.count())));
      co_return out;
    }
    std::optional<std::expected<DeltaChunk, llm::LlmError>>& item = *polled;
    if (!item) {
      co_return out;
    }
    if (!*item) {
      log::warn(kTarget, std::format("voice: mid-stream error model={} error={}", model,
                                     to_string(item->error())));
      out.fail(AttemptFailure::from_llm_error(TASK, model, item->error()));
      co_return out;
    }
    DeltaChunk chunk = std::move(**item);
    if (chunk.usage) {
      out.usage = chunk.usage;
    }
    if (chunk.generation_id) {
      out.generation_id = std::move(chunk.generation_id);
    }
    if (chunk.model) {
      out.served_model = std::move(chunk.model);
    }
    if (chunk.content) {
      out.text += *chunk.content;
      sink(ProtocolFrame::Delta{.message_id = message_id, .content = std::move(*chunk.content)});
    }
    if (chunk.finish_reason == "length" || chunk.finish_reason == "content_filter") {
      out.truncated = true;
    }
  }
}

// The history as the model reads it, behind the system prompt.
std::vector<llm::openrouter::ChatMessage> messages_of(std::string system,
                                                      std::vector<chat::ChatMessage> history) {
  std::vector<llm::openrouter::ChatMessage> out;
  out.push_back({.role = "system", .content = std::move(system)});
  for (chat::ChatMessage& row : history) {
    // Some providers refuse a message without text, such as a picture's.
    if (!row.content.empty() && (row.role == "assistant" || row.role == "user")) {
      out.push_back({.role = std::move(row.role), .content = std::move(row.content)});
    }
  }
  return out;
}

std::optional<std::string> recall_block(std::optional<std::optional<Recall>> recalled,
                                        core::RecallGate gate, const VoiceTurn& turn) {
  if (!recalled) {
    return std::nullopt;
  }
  if (!*recalled) {
    log::warn(kTarget, std::format("voice: per-turn recall exceeded its budget — no recall block "
                                   "this turn session_id={} budget_ms={}",
                                   turn.session_id.to_string(), turn.recall_budget.count()));
    return std::nullopt;
  }
  auto [profile_groups, relationship_facts] = std::move((*recalled)->first).render(gate);
  return render_recall_block(std::move(profile_groups), std::move(relationship_facts));
}

ProtocolFrame voice_failed(const std::vector<AttemptFailure>& failures) {
  ProtocolFrame out = chain_failed(failures);
  auto& error = std::get<ProtocolFrame::Error>(out.value);
  error.message = "voice generation failed on all candidates";
  error.user_message = "对方暂时说不出话，请稍后再试";
  return out;
}

// Asks one model after another until one has said something, stores what it said and ends the
// stream.
asio::awaitable<void> speak(AppState state, VoiceTurn turn,
                            llm::model_config::ResolvedVoice resolved, ChatRequest req,
                            FrameSink sink) {
  std::vector<std::string> chain{std::move(resolved.model)};
  chain.insert(chain.end(), resolved.fallback_model.begin(), resolved.fallback_model.end());
  const core::Uuid id = new_ulid();
  const std::string message_id = ulid_string(id);

  Hop served;
  std::optional<core::Value> usage;
  std::optional<std::string> generation_id;
  std::vector<AttemptFailure> failures;
  for (const std::string& model : chain) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    served = co_await run_hop(state, req, model, message_id, sink);
    if (served.failure) {
      failures.push_back(std::move(*served.failure));
    }
    usage = served.usage ? std::optional(core::Value(core::Json(*served.usage))) : std::nullopt;
    generation_id.reset();
    // A model given up on may have answered, and was paid for all the same.
    if (served.generation_id) {
      generation_id =
          co_await record_generation(state.pool, GenerationRecord{
                                                     .task = std::string(TASK),
                                                     .session_id = turn.session_id,
                                                     .generation_id = served.generation_id,
                                                     .model = served.served_model,
                                                     .served_model = served.served_model,
                                                     .usage = usage,
                                                 });
    }
    if (!served.text.empty()) {
      break;
    }
  }
  if (served.text.empty()) {
    sink(voice_failed(failures));
    co_return;
  }

  core::Value metadata = core::Value::object();
  metadata["affinity_scope"] = core::Value(core::Json(turn.affinity_scope));
  metadata["memory_scope"] = core::Value(core::Json(turn.memory_scope));
  const SplitFailures split = split_failures(failures);
  const auto stored = co_await chat::insert_voice_assistant_message(
      state.pool, turn.session_id, turn.user_message_id, id, std::move(served.text), generation_id,
      served.truncated, std::move(metadata), column_of(split.llm_attempts),
      column_of(split.gateway_errors));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!stored) {
    log::error(kTarget, std::format("voice: assistant persist failed — reply not saved error={}",
                                    store::to_string(stored.error())));
  }
  sink(ProtocolFrame::Done{
      .message_id = message_id,
      .truncated = served.truncated,
      .usage = filter_usage_keys(std::move(usage), state.config->openrouter_usage_hidden_keys),
      .generation_id = std::move(generation_id),
  });
}

} // namespace

void to_json(core::Json& j, const VoiceBootstrap& value) {
  j = core::Json{
      {"insights", value.insights},
      {"prev_call", or_null(value.prev_call)},
      {"prev_session_id", or_null(value.prev_session_id)},
      {"effects", value.effects},
      {"needs", or_null(value.needs)},
      {"story", or_null(value.story)},
      {"created_at", value.created_at},
  };
}

void from_json(const core::Json& j, VoiceBootstrap& value) {
  value = core::detail::read_struct(j, [](core::detail::Fields& fields) {
    return VoiceBootstrap{
        .insights = fields.required<std::vector<std::string>>("insights"),
        .prev_call = fields.defaulted_option<std::string>("prev_call"),
        .prev_session_id = fields.defaulted_option<core::Uuid>("prev_session_id"),
        .effects = fields.defaulted<std::vector<core::ActiveEffect>>("effects", {}),
        .needs = fields.defaulted_option<core::Needs>("needs"),
        .story = fields.defaulted_option<std::string>("story"),
        .created_at = fields.required<core::Timestamp>("created_at"),
    };
  });
}

BootstrapPlan plan_bootstrap(const core::Value& session_metadata) {
  const core::Value* marker = core::detail::find_field(session_metadata, VOICE_BOOTSTRAP_KEY);
  if (marker == nullptr) {
    return {.value = BootstrapPlan::Assemble{}};
  }
  auto snapshot = read_snapshot(*marker);
  if (!snapshot) {
    return {.value = BootstrapPlan::Malformed{}};
  }
  return {.value = std::move(*snapshot)};
}

std::size_t recall_query_chars(std::string_view content) {
  std::size_t count = 0;
  for (std::size_t pos = 0; pos < content.size();) {
    count += core::is_alphanumeric(core::next_char(content, pos)) ? 1 : 0;
  }
  return count;
}

std::optional<std::string> render_recall_block(handlers::ProfileGroups profile_groups,
                                               std::vector<std::string> relationship_facts) {
  std::tie(profile_groups, relationship_facts) =
      memory_hygiene::prune_recalled(std::move(profile_groups), std::move(relationship_facts));
  const auto [profile, relationship] =
      prompt::render_recall_sections(profile_groups, relationship_facts);
  std::string out;
  if (profile) {
    out = "[user_profile]\n" + *profile;
  }
  if (relationship) {
    out += (out.empty() ? "" : "\n\n") + std::string("[shared_memories]\n") + *relationship;
  }
  return out.empty() ? std::nullopt : std::optional(std::move(out));
}

std::optional<std::string> render_bootstrap(const VoiceBootstrap& b, core::RecallGate gate,
                                            const core::Habits& habits) {
  std::string out;
  const auto open = [&out](std::string_view label) {
    out += (out.empty() ? "" : "\n\n") + std::string(label);
  };
  bool about = false;
  for (const std::string& insight : b.insights) {
    const std::string_view bullet = core::trim(insight);
    if (bullet.empty() || !handlers::insight_bullet_allowed(bullet, gate)) {
      continue;
    }
    if (!about) {
      open("[关于他]");
      about = true;
    }
    out += std::format("\n- {}", bullet);
  }
  if (const auto story = spoken(b.story)) {
    open(std::format("[你们的故事]\n{}", *story));
  }
  if (const auto prev = spoken(b.prev_call)) {
    open(std::format("[上次通话]\n{}", *prev));
  }
  const auto lingering = prompt::body_state(b.effects);
  std::optional<std::string> wants;
  if (b.needs) {
    constexpr std::int64_t kSecond = 1'000'000;
    const std::int64_t micros = ((b.created_at.timestamp_micros() % kSecond) + kSecond) % kSecond;
    wants = prompt::needs_line(*b.needs, habits, static_cast<double>(micros) / 1e6);
  }
  if (lingering || wants) {
    open("[身体状态]");
  }
  if (lingering) {
    out += "\n" + *lingering;
  }
  if (wants) {
    out += "\n此刻的需要：" + *wants;
  }
  return out.empty() ? std::nullopt : std::optional(std::move(out));
}

std::optional<std::string> render_prev_call(std::span<const chat::ChatMessageSlim> rows) {
  std::string out;
  for (const chat::ChatMessageSlim& row : rows) {
    const std::string_view content = core::trim(row.content);
    if (content.empty() || (row.role != "user" && row.role != "assistant")) {
      continue;
    }
    out += std::format("{}{}：{}", out.empty() ? "" : "\n", row.role == "user" ? "用户" : "她",
                       content);
  }
  return out.empty() ? std::nullopt : std::optional(std::move(out));
}

std::optional<std::string> story_from_arc(std::string_view opening, std::string_view arc) {
  std::string out;
  for (const std::string_view part : {opening, arc}) {
    if (!core::trim(part).empty()) {
      out += (out.empty() ? "" : "\n") + std::string(part);
    }
  }
  return out.empty() ? std::nullopt : std::optional(std::move(out));
}

std::string build_voice_prompt(const core::PersonaGenome& genome, std::string_view directive,
                               const std::optional<std::string>& bootstrap,
                               const std::optional<core::Affinity>& affinity,
                               core::AffinityScope affinity_scope,
                               const std::optional<std::string>& recall) {
  std::string out = std::format("{}\n\n{}", genome.system_prompt, directive);
  std::optional<std::string> line;
  if (affinity) {
    line = relationship_line(*affinity, affinity_scope);
  }
  for (const std::optional<std::string>* part : {&bootstrap, &std::as_const(line), &recall}) {
    if (*part) {
      out += "\n\n" + **part;
    }
  }
  return out;
}

asio::awaitable<void> run_voice_turn(AppState state, VoiceTurn turn,
                                     llm::model_config::ResolvedVoice resolved, FrameSink sink) {
  BootstrapPlan plan = plan_bootstrap(turn.session_metadata);
  if (std::holds_alternative<BootstrapPlan::Malformed>(plan.value)) {
    log::warn(kTarget, std::format("voice: unreadable voice_bootstrap metadata — injecting "
                                   "nothing, never rewriting session_id={}",
                                   turn.session_id.to_string()));
  }
  const auto [insight_mode, x_on, y_on] = core::resolve(turn.memory_scope);
  const bool recalls = resolved.recall && (x_on || y_on) &&
                       recall_query_chars(turn.content) >= VOICE_RECALL_MIN_QUERY_CHARS;
  Reads reads;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await read_all(state, turn, std::holds_alternative<BootstrapPlan::Assemble>(plan.value),
                    recalls, &reads);

  // `read_all` has filled the three parts every turn has.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  auto& persona = reads.persona.value();
  if (!persona || !*persona) {
    sink(internal_error("persona instance not found"));
    co_return;
  }
  // A relationship that cannot be read is one that is not there.
  std::optional<core::Affinity> affinity =
      // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
      std::move(reads.affinity.value()).value_or(std::optional<core::Affinity>{});
  core::RecallGate gate = core::RecallGate::STRANGER;
  if (affinity) {
    affinity->apply_time_decay();
    affinity->refresh_endpoints(state.config->affinity_tuning);
    gate = core::RecallGate::from_affinity(*affinity);
  }
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  auto& history = reads.history.value();
  if (!history) {
    log::warn(kTarget, std::format("voice: history read failed error={}",
                                   store::to_string(history.error())));
    ProtocolFrame failed = internal_error("history read failed");
    std::get<ProtocolFrame::Error>(failed.value).retryable = true;
    sink(std::move(failed));
    co_return;
  }

  std::optional<VoiceBootstrap> bootstrap;
  if (auto* frozen = std::get_if<BootstrapPlan::Frozen>(&plan.value)) {
    bootstrap = std::move(*frozen);
  } else if (reads.assembled) {
    bootstrap = co_await settle_bootstrap(state.pool, turn.session_id, std::move(*reads.assembled));
  }
  std::optional<std::string> begun;
  if (bootstrap) {
    begun = render_bootstrap(*bootstrap, gate, prompt::persona_habits(**persona));
    if (auto frame = body_state_frame(turn.user_message_id, bootstrap->effects, bootstrap->needs)) {
      sink(std::move(*frame));
    }
  }
  const std::optional<std::string> recalled = recall_block(std::move(reads.recalled), gate, turn);

  ChatRequest req;
  req.messages = messages_of(build_voice_prompt((*persona)->genome, resolved.directive, begun,
                                                affinity, turn.affinity_scope, recalled),
                             std::move(*history));
  req.temperature = static_cast<float>(resolved.temperature);
  req.max_tokens = resolved.max_tokens;
  req.sampling = resolved.sampling;
  req.task = std::string(TASK);
  co_await speak(std::move(state), std::move(turn), std::move(resolved), std::move(req),
                 std::move(sink));
}

} // namespace eros::server::pipeline
