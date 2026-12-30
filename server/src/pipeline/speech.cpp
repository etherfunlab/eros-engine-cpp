// SPDX-License-Identifier: MIT
#include "pipeline/speech.hpp"

#include "app_state.hpp"
#include "cancelled.hpp"
#include "log.hpp"
#include "pipeline/burst.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/relationship_line.hpp"
#include "pipeline/signals.hpp"
#include "task.hpp"
#include "timeout.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/json.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/text.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline {

namespace asio = boost::asio;

namespace {

namespace chat = store::repo::chat;
using llm::openrouter::ChatRequest;
using llm::openrouter::DeltaChunk;
using llm::openrouter::DeltaStream;
using log::kTarget;
using Clock = std::chrono::steady_clock;

constexpr std::string_view TASK = "chat_speech";
// The rows before the line that the model sees.
constexpr std::size_t EARLIER_ROWS = 4;

constexpr std::string_view TONE_EMOTIONAL =
    "She said this in the grip of a feeling, unguarded: let it show in the delivery.";
constexpr std::string_view TONE_EROTIC_ADDS =
    "She wants the other person: soft, slow, close, alluring.";
constexpr std::string_view TONE_FOCUSED =
    "She said this with her mind on her work: brisk, even, brief.";
constexpr std::string_view TONE_MEAN =
    "She said this while angry at the other person: cold, clipped, with an edge.";
constexpr std::string_view TONE_DROWSY = "She said this just after waking up: sleepy, slow, soft.";

bool blank(std::string_view text) { return core::trim(text).empty(); }

// `Shared`: what every message of a request is prepared with.
struct Shared {
  core::Uuid session_id;
  std::string head;
  bool rewrite = false;
  std::optional<core::Affinity> affinity;
  llm::model_config::ResolvedSpeech resolved;
};

ProtocolFrame item_error(const core::Uuid& id, std::string code, std::string message) {
  return ProtocolFrame::ItemError{
      .message_id = id.to_string(),
      .code = std::move(code),
      .message = std::move(message),
  };
}

// What one model made of a line.
struct Hop {
  std::string text;
  std::optional<llm::openrouter::UsageBlock> usage;
  std::optional<std::string> generation_id;
  std::optional<std::string> served_model;
  // The model stopped early, or its stream broke off.
  bool truncated = false;
};

// Streams the answer of `model` to `sink`. White space before the first words is held back, so a
// model that gives nothing else sends nothing.
asio::awaitable<Hop> run_hop(AppState state, ChatRequest req, std::string model,
                             std::string message_id, FrameSink sink) {
  Hop out;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto opened = co_await timeout<std::expected<DeltaStream, llm::LlmError>>(
      STREAM_OPEN_TIMEOUT, state.openrouter->execute_stream_as(std::move(req), model));
  if (!opened) {
    log::warn(kTarget, std::format("speech: open timeout model={}", model));
    co_return out;
  }
  if (!*opened) {
    log::warn(kTarget, std::format("speech: open stream failed model={} error={}", model,
                                   to_string(opened->error())));
    co_return out;
  }
  DeltaStream stream = std::move(**opened);
  const Clock::time_point deadline = Clock::now() + STREAM_TOTAL_TIMEOUT;
  while (true) {
    auto polled = co_await timeout<std::optional<std::expected<DeltaChunk, llm::LlmError>>>(
        deadline - Clock::now(), stream.next());
    if (!polled) {
      log::warn(kTarget, std::format("speech: total timeout model={}", model));
      out.truncated = true;
      co_return out;
    }
    std::optional<std::expected<DeltaChunk, llm::LlmError>>& item = *polled;
    if (!item) {
      co_return out;
    }
    if (!*item) {
      log::warn(kTarget, std::format("speech: mid-stream error model={} error={}", model,
                                     to_string(item->error())));
      out.truncated = true;
      co_return out;
    }
    DeltaChunk chunk = std::move(**item);
    if (chunk.usage) {
      out.usage = std::move(chunk.usage);
    }
    if (chunk.generation_id) {
      out.generation_id = std::move(chunk.generation_id);
    }
    if (chunk.model) {
      out.served_model = std::move(chunk.model);
    }
    if (chunk.content) {
      const bool held = blank(out.text);
      out.text += *chunk.content;
      if (!blank(out.text)) {
        sink(ProtocolFrame::Delta{
            .message_id = message_id,
            .content = held ? out.text : std::move(*chunk.content),
        });
      }
    }
    if (chunk.finish_reason == "length" || chunk.finish_reason == "content_filter") {
      out.truncated = true;
    }
  }
}

// The rows before `row`, the newest `EARLIER_ROWS` of them; none, after a warning, when they
// cannot be read.
asio::awaitable<std::vector<EarlierLine>> earlier_lines(store::Pool pool, core::Uuid session_id,
                                                        core::Uuid id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto rows = co_await chat::history_up_to(pool, session_id, id,
                                           static_cast<std::int64_t>(EARLIER_ROWS + 1));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  std::vector<EarlierLine> out;
  if (!rows) {
    log::warn(kTarget, std::format("speech: earlier rows read failed; no transcript error={}",
                                   store::to_string(rows.error())));
    co_return out;
  }
  for (chat::ChatMessage& row : *rows) {
    if (row.id != id && (row.role == "user" || row.role == "assistant")) {
      out.push_back({.role = std::move(row.role), .content = std::move(row.content)});
    }
  }
  if (out.size() > EARLIER_ROWS) {
    out.erase(out.begin(), out.end() - static_cast<std::ptrdiff_t>(EARLIER_ROWS));
  }
  co_return out;
}

std::optional<std::string> tone_of(const std::optional<core::Value>& metadata) {
  if (!metadata) {
    return std::nullopt;
  }
  const core::Value* tone = core::detail::find_field(*metadata, "tone");
  return tone != nullptr && tone->is_string() ? std::optional(tone->get<std::string>())
                                              : std::nullopt;
}

// `item`: one message, from its row to its last frame.
asio::awaitable<void> item(AppState state, std::shared_ptr<const Shared> shared, core::Uuid id,
                           FrameSink sink) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto found = co_await chat::message_by_id_in_session(state.pool, shared->session_id, id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!found) {
    log::warn(kTarget,
              std::format("speech: message read failed error={}", store::to_string(found.error())));
    sink(item_error(id, "generation_failed", "the message could not be read"));
    co_return;
  }
  if (!*found) {
    sink(item_error(id, "not_found", "no such message in this session"));
    co_return;
  }
  const chat::ChatMessage& row = **found;
  if (row.role != "assistant" || blank(row.content)) {
    sink(item_error(id, "not_speakable", "only her messages with text can be spoken"));
    co_return;
  }

  const llm::model_config::ResolvedSpeech& resolved = shared->resolved;
  SpeechInput in{
      .persona_head = shared->head,
      .base = resolved.base,
      .rewrite = shared->rewrite,
      .tone = tone_of(row.metadata),
      .line = row.content,
  };
  in.earlier = co_await earlier_lines(state.pool, shared->session_id, id);
  if (shared->affinity) {
    in.relationship = relationship_line(*shared->affinity, row_scope(row.metadata));
  }
  ChatRequest req;
  req.messages = build_speech_messages(in);
  req.temperature = static_cast<float>(resolved.temperature);
  req.max_tokens = resolved.max_tokens;
  req.sampling = resolved.sampling;
  req.task = std::string(TASK);

  std::vector<std::string> chain{resolved.model};
  chain.insert(chain.end(), resolved.fallback_model.begin(), resolved.fallback_model.end());
  Hop served;
  std::optional<core::Value> usage;
  std::optional<std::string> generation_id;
  for (const std::string& model : chain) {
    served = co_await run_hop(state, req, model, id.to_string(), sink);
    usage = served.usage ? std::optional(core::Value(core::Json(*served.usage))) : std::nullopt;
    generation_id.reset();
    // A model given up on has answered and was paid for all the same.
    if (served.generation_id) {
      generation_id =
          co_await record_generation(state.pool, GenerationRecord{
                                                     .task = std::string(TASK),
                                                     .session_id = shared->session_id,
                                                     .generation_id = served.generation_id,
                                                     .model = served.served_model,
                                                     .served_model = served.served_model,
                                                     .usage = usage,
                                                 });
    }
    // Only a model that gave nothing but white space gives way to the next: none of it was sent.
    if (!blank(served.text)) {
      break;
    }
  }
  if (blank(served.text)) {
    sink(item_error(id, "generation_failed", "no model produced the line"));
    co_return;
  }
  sink(ProtocolFrame::SpeechDone{
      .message_id = id.to_string(),
      .text = std::string(core::trim(served.text)),
      .truncated = served.truncated,
      .usage = filter_usage_keys(std::move(usage), state.config->openrouter_usage_hidden_keys),
      .generation_id = std::move(generation_id),
      .model = std::move(served.served_model),
  });
}

// The affinity as a chat turn reads it, decayed to now; none without a row, or, after a warning,
// when it cannot be read.
asio::awaitable<std::optional<core::Affinity>> load_affinity(AppState state, core::Uuid session) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto loaded = co_await store::repo::affinity::load(state.pool, session);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!loaded) {
    log::warn(kTarget, std::format("speech: affinity read failed; no relationship line error={}",
                                   store::to_string(loaded.error())));
    co_return std::nullopt;
  }
  if (*loaded) {
    (*loaded)->apply_time_decay();
    (*loaded)->refresh_endpoints(state.config->affinity_tuning);
  }
  co_return std::move(*loaded);
}

} // namespace

std::optional<std::string> tone_sentence(std::optional<std::string_view> tone) {
  if (tone == "emotional") {
    return std::string(TONE_EMOTIONAL);
  }
  if (tone == "erotic") {
    return std::format("{} {}", TONE_EMOTIONAL, TONE_EROTIC_ADDS);
  }
  if (tone == "focused") {
    return std::string(TONE_FOCUSED);
  }
  if (tone == "mean") {
    return std::string(TONE_MEAN);
  }
  if (tone == "drowsy") {
    return std::string(TONE_DROWSY);
  }
  return std::nullopt;
}

core::AffinityScope row_scope(const std::optional<core::Value>& metadata) {
  if (!metadata) {
    return {};
  }
  const core::Value* scope = core::detail::find_field(*metadata, "affinity_scope");
  if (scope == nullptr) {
    return {};
  }
  try {
    return core::Json(*scope).get<core::AffinityScope>();
  } catch (const core::Json::exception&) {
    return {};
  }
}

std::vector<llm::openrouter::ChatMessage> build_speech_messages(const SpeechInput& in) {
  std::string system = std::format("{}\n\n{}\n\n{}\n\n{}", in.persona_head, in.base,
                                   in.rewrite ? llm::model_config::SPEECH_MODE_REWRITE
                                              : llm::model_config::SPEECH_MODE_VERBATIM,
                                   llm::model_config::SPEECH_TAGS_GUIDANCE);
  for (const std::optional<std::string>& part : {tone_sentence(in.tone), in.relationship}) {
    if (part) {
      system += "\n\n" + *part;
    }
  }
  std::string transcript;
  for (const EarlierLine& earlier : in.earlier) {
    if (!blank(earlier.content)) {
      transcript += std::format("{}{}: {}", transcript.empty() ? "" : "\n",
                                earlier.role == "assistant" ? "Her" : "User", earlier.content);
    }
  }
  std::string user;
  if (!transcript.empty()) {
    user = std::format("Earlier lines (context only):\n{}\n\n", transcript);
  }
  user += "The line to prepare:\n" + in.line;
  return {
      {.role = "system", .content = std::move(system)},
      {.role = "user", .content = std::move(user)},
  };
}

asio::awaitable<void> run_speech(AppState state, SpeechJob job,
                                 llm::model_config::ResolvedSpeech resolved, FrameSink sink) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto persona = co_await store::repo::persona::load_companion(state.pool, job.instance_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!persona || !*persona) {
    sink(internal_error("persona instance not found"));
    co_return;
  }
  auto affinity = co_await load_affinity(state, job.relationship);
  const auto shared = std::make_shared<const Shared>(Shared{
      .session_id = job.session_id,
      .head = std::move((*persona)->genome.system_prompt),
      .rewrite = job.rewrite,
      .affinity = std::move(affinity),
      .resolved = std::move(resolved),
  });
  std::optional<asio::awaitable<void>> all;
  for (const core::Uuid& id : job.message_ids) {
    auto next = item(state, shared, id, sink);
    if (all) {
      next = join(std::move(*all), std::move(next));
    }
    all.emplace(std::move(next));
  }
  if (all) {
    co_await std::move(*all);
  }
  sink(ProtocolFrame::SpeechFinal{});
}

} // namespace eros::server::pipeline
