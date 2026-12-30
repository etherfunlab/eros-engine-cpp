// SPDX-License-Identifier: MIT
#include "pipeline/output_filter.hpp"

#include "app_state.hpp"
#include "log.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/signals.hpp"
#include "prompt/memory_hygiene.hpp"
#include "timeout.hpp"

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/llm/stream_clean.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::pipeline {

namespace asio = boost::asio;

namespace {

using llm::failure::AttemptFailure;
using llm::failure::GatewayError;
using llm::failure::GatewayKind;
using llm::openrouter::ChatRequest;
using llm::openrouter::DeltaChunk;
using llm::openrouter::DeltaStream;
using log::kTarget;
using Clock = std::chrono::steady_clock;

constexpr std::string_view TASK = "chat_output_filter";

// Refusals looked for in the head of a text, lowercase.
constexpr auto REFUSAL_PATTERNS_HEAD = std::to_array<std::string_view>({
    "抱歉，我无法",
    "抱歉，我不能",
    "对不起，我无法",
    "对不起，我不能",
    "抱歉，无法",
    "对不起，无法",
    "很抱歉，我无法",
    "很抱歉，我不能",
    "i'm sorry, but i can't",
    "i'm sorry, but i cannot",
    "i cannot rewrite",
    "i can't rewrite",
    "i cannot help",
    "i can't help",
    "i won't be able to",
    "i'm not able to",
    "i am not able to",
    "as an ai",
    "i apologize, but",
    "sorry, i can't",
    "sorry, i cannot",
    "unfortunately, i can't",
    "unfortunately, i cannot",
});

// Verbs that make a refusal of a text shorter than `MIN_FILTERED_OUTPUT_CHARS`, lowercase.
constexpr auto REFUSAL_SHORT_VERBS = std::to_array<std::string_view>({
    "无法",
    "不能",
    "拒绝",
    "won't",
    "cannot",
    "can't",
    "unable",
    "refuse",
});

constexpr std::size_t REFUSAL_HEAD_SCAN_CHARS = 120;
constexpr std::size_t MIN_FILTERED_OUTPUT_CHARS = 80;

// The first `chars` characters of `text`, each lowercased. `str::to_lowercase` differs in the final
// sigma alone, which no pattern holds.
std::string lowercase_head(std::string_view text, std::size_t chars) {
  std::string out;
  std::size_t pos = 0;
  for (std::size_t taken = 0; taken < chars && pos < text.size(); ++taken) {
    out += memory_hygiene::to_lowercase(core::next_char(text, pos));
  }
  return out;
}

bool contains_any(std::string_view text, std::span<const std::string_view> patterns) {
  return std::ranges::any_of(patterns, [text](std::string_view p) { return text.contains(p); });
}

// One model's rewrite as it streams.
struct Rewrite {
  llm::stream_clean::StreamCleaner cleaner;
  // How much of the cleaned text has gone out, in bytes.
  std::size_t emitted_len = 0;
  // The head has passed the refusal scan, and the text goes out as it comes.
  bool go = false;
  std::optional<llm::openrouter::UsageBlock> usage;
  std::optional<std::string> generation_id;
  std::optional<std::string> served_model;
  std::optional<std::string> finish_reason;
  // Why the stream was given up on.
  std::optional<std::string_view> abort_reason;

  void fail(AttemptFailure failure, std::vector<AttemptFailure>& failures) {
    abort_reason = failure_pointer(failure);
    failures.push_back(std::move(failure));
  }

  // Takes one chunk in; `abort_reason` is set when it ends the attempt.
  void take(DeltaChunk chunk, const FilterEvents& events) {
    if (chunk.usage) {
      usage = chunk.usage;
    }
    if (chunk.generation_id) {
      generation_id = std::move(chunk.generation_id);
    }
    if (chunk.model) {
      served_model = std::move(chunk.model);
    }
    if (chunk.finish_reason) {
      finish_reason = std::move(chunk.finish_reason);
    }
    // Judged before the chunk's own text goes out: a blocked generation often ends with both in one
    // frame. A rewrite cut by `length` is served.
    if (finish_reason == "content_filter") {
      abort_reason = "content_filter";
      return;
    }
    if (!chunk.content) {
      return;
    }
    cleaner.push(*chunk.content);
    const std::string stable = cleaner.stable();
    if (!go && core::char_count(stable) >= REFUSAL_HEAD_SCAN_CHARS) {
      if (refusal_in_head(stable)) {
        abort_reason = "refusal_pattern";
        return;
      }
      go = true;
    }
    if (go && stable.size() > emitted_len) {
      events.delta(stable.substr(emitted_len));
      emitted_len = stable.size();
    }
  }
};

ChatRequest request_for(const llm::model_config::ResolvedOutputFilter& filter,
                        const std::string& model, const std::string& original) {
  ChatRequest req;
  req.model = model;
  req.messages = {
      {.role = "system", .content = filter.filter_prompt},
      {.role = "user", .content = original},
  };
  req.temperature = static_cast<float>(filter.temperature);
  req.max_tokens = filter.max_tokens;
  req.sampling = filter.sampling;
  req.task = std::string(TASK);
  return req;
}

// Streams `model`'s rewrite into `rewrite`, opening and reading under one deadline. Its references
// are to the frame that awaits it.
asio::awaitable<void> stream_rewrite(const AppState& state, ChatRequest req,
                                     const std::string& model, const FilterEvents& events,
                                     Rewrite& rewrite, std::vector<AttemptFailure>& failures,
                                     Clock::duration limit) {
  const Clock::time_point deadline = Clock::now() + limit;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto opened = co_await timeout<std::expected<DeltaStream, llm::LlmError>>(
      limit, state.openrouter->execute_stream_as(std::move(req), model));
  if (!opened) {
    rewrite.fail(filter_timeout_failure(std::string(TASK), model), failures);
    co_return;
  }
  if (!*opened) {
    rewrite.fail(AttemptFailure::from_llm_error(TASK, model, opened->error()), failures);
    co_return;
  }
  DeltaStream stream = std::move(**opened);
  while (!rewrite.abort_reason) {
    auto polled = co_await timeout<std::optional<std::expected<DeltaChunk, llm::LlmError>>>(
        deadline - Clock::now(), stream.next());
    if (!polled) {
      rewrite.fail(filter_timeout_failure(std::string(TASK), model), failures);
      co_return;
    }
    std::optional<std::expected<DeltaChunk, llm::LlmError>>& item = *polled;
    if (!item) {
      co_return;
    }
    if (!*item) {
      rewrite.fail(AttemptFailure::from_llm_error(TASK, model, item->error()), failures);
      co_return;
    }
    rewrite.take(std::move(**item), events);
  }
}

} // namespace

AttemptFailure filter_timeout_failure(std::string task, std::string model) {
  return {
      .value =
          GatewayError{
              .task = std::move(task),
              .model = std::move(model),
              .kind = GatewayKind::TotalTimeout,
              .message = std::format("filter timeout after {}s", FILTER_TIMEOUT.count()),
          },
  };
}

std::string_view failure_pointer(const AttemptFailure& failure) {
  return std::holds_alternative<llm::failure::UpstreamAttempt>(failure.value) ? "upstream_error"
                                                                              : "gateway_error";
}

bool operation_hit_upstream(std::span<const AttemptFailure> failures) {
  return std::ranges::any_of(failures, [](const AttemptFailure& failure) {
    return std::holds_alternative<llm::failure::UpstreamAttempt>(failure.value);
  });
}

std::string_view operation_failure_pointer(std::span<const AttemptFailure> failures) {
  return operation_hit_upstream(failures) ? "upstream_error" : "gateway_error";
}

bool refusal_in_head(std::string_view text) {
  return contains_any(lowercase_head(text, REFUSAL_HEAD_SCAN_CHARS), REFUSAL_PATTERNS_HEAD);
}

std::optional<std::string_view>
filter_output_invalidity(std::string_view text, const std::optional<std::string>& finish_reason) {
  if (finish_reason == "content_filter") {
    return "content_filter";
  }
  if (refusal_in_head(text)) {
    return "refusal_pattern";
  }
  if (core::char_count(text) < MIN_FILTERED_OUTPUT_CHARS) {
    return contains_any(lowercase_head(text, MIN_FILTERED_OUTPUT_CHARS), REFUSAL_SHORT_VERBS)
               ? "refusal_pattern"
               : "too_short";
  }
  return std::nullopt;
}

void to_json(core::Json& j, const FilterAttemptFailure& value) {
  j = core::Json::object();
  j["model"] = value.model;
  j["reason"] = std::string(value.reason);
  if (value.emitted) {
    j["emitted"] = true;
  }
}

asio::awaitable<FilterRun> run_output_filter(AppState state, core::Uuid session_id,
                                             llm::model_config::ResolvedOutputFilter filter,
                                             std::string original, FilterEvents events,
                                             Clock::duration limit) {
  FilterRun out;
  out.f_client_msg_id = "f_" + ulid_string(new_ulid());
  std::vector<std::string> chain{filter.model};
  chain.insert(chain.end(), filter.fallback_model.begin(), filter.fallback_model.end());
  for (std::size_t index = 0; index < chain.size(); ++index) {
    const std::string& model = chain[index];
    Rewrite rewrite;
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await stream_rewrite(state, request_for(filter, model, original), model, events, rewrite,
                            out.failures, limit);
    // One row per attempt, a failed one's too, once all its stream had to say is known.
    std::optional<core::Value> usage;
    if (rewrite.usage) {
      usage = core::Value(core::Json(*rewrite.usage));
    }
    std::optional<std::string> generation_id =
        co_await record_generation(state.pool, GenerationRecord{
                                                   .task = std::string(TASK),
                                                   .session_id = session_id,
                                                   .generation_id = rewrite.generation_id,
                                                   .model = model,
                                                   .served_model = rewrite.served_model,
                                                   .usage = std::move(usage),
                                               });
    if (rewrite.abort_reason) {
      log::warn(kTarget, std::format("filter: attempt aborted; walking to next model model={} "
                                     "invalidity={} emitted={}",
                                     model, *rewrite.abort_reason, rewrite.go));
      out.attempts.push_back(
          {.model = model, .reason = *rewrite.abort_reason, .emitted = rewrite.go});
      if (rewrite.go) {
        events.superseded();
      }
      continue;
    }

    std::string full = rewrite.cleaner.full_clean();
    if (!rewrite.go) {
      const std::optional<std::string_view> reason =
          full.empty() ? std::optional<std::string_view>("empty")
                       : filter_output_invalidity(full, rewrite.finish_reason);
      if (reason) {
        log::warn(kTarget, std::format("filter: output failed validity gate; walking to next model "
                                       "model={} invalidity={}",
                                       model, *reason));
        out.attempts.push_back({.model = model, .reason = *reason});
        continue;
      }
    }
    if (full.size() > rewrite.emitted_len) {
      events.delta(full.substr(rewrite.emitted_len));
    }
    out.served = FilterRun::Served{
        .text = std::move(full),
        .retries = static_cast<std::uint32_t>(index),
        .model = std::move(rewrite.served_model).value_or(model),
        .generation_id = std::move(generation_id),
    };
    co_return out;
  }
  co_return out;
}

} // namespace eros::server::pipeline
