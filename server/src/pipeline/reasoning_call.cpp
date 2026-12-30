// SPDX-License-Identifier: MIT
#include "pipeline/reasoning_call.hpp"

#include "app_state.hpp"
#include "log.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/signals.hpp"
#include "timeout.hpp"

#include "eros/core/debug_str.hpp"
#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
#include "eros/llm/byte_bpe.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <chrono>
#include <expected>
#include <format>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline {

namespace {

namespace asio = boost::asio;
using llm::failure::AttemptFailure;
using llm::failure::GatewayError;
using llm::failure::GatewayKind;
using llm::openrouter::DeltaChunk;
using llm::openrouter::DeltaStream;
using log::kTarget;
using Clock = std::chrono::steady_clock;

// What one model's stream gave.
struct Attempt {
  std::string content;
  std::string reasoning;
  std::optional<llm::openrouter::UsageBlock> usage;
  std::optional<std::string> generation_id;
  std::optional<std::string> served_model;
  std::optional<std::string> finish_reason;

  void take(const ReasoningSink& on_reasoning, DeltaChunk chunk) {
    if (chunk.reasoning) {
      reasoning += *chunk.reasoning;
      on_reasoning(std::move(*chunk.reasoning));
    }
    if (chunk.content) {
      content += *chunk.content;
    }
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
  }
};

AttemptFailure timeout_failure(const std::string& task, const std::string& model, GatewayKind kind,
                               Clock::duration limit, std::string_view what) {
  return {
      .value =
          GatewayError{
              .task = task,
              .model = model,
              .kind = kind,
              .message =
                  std::format("{} {} timeout after {}s", task, what,
                              std::chrono::duration_cast<std::chrono::seconds>(limit).count()),
          },
  };
}

llm::openrouter::ChatRequest request_of(const JudgeCall& call, const std::string& model) {
  llm::openrouter::ChatRequest request;
  request.model = model;
  request.messages.push_back({.role = "system", .content = call.system});
  request.messages.push_back({.role = "user", .content = call.user});
  request.temperature = call.temperature;
  request.max_tokens = call.max_tokens;
  request.sampling = call.sampling;
  request.response_format = call.response_format;
  request.task = call.task;
  return request;
}

// Reads `model`'s stream into `attempt`; what ended it early, or none once it is whole. Its
// references are to the call's own frame, which awaits it.
asio::awaitable<std::optional<AttemptFailure>>
run_attempt(const AppState& state, const JudgeCall& call, const std::string& model,
            const ReasoningSink& on_reasoning, Attempt& attempt) {
  const Clock::time_point deadline = Clock::now() + call.attempt_budget;
  const Clock::duration open_limit = std::min(call.open_cap, call.attempt_budget);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto opened = co_await timeout<std::expected<DeltaStream, llm::LlmError>>(
      open_limit, state.openrouter->execute_stream_as(request_of(call, model), model));
  if (!opened) {
    co_return timeout_failure(call.task, model, GatewayKind::OpenTimeout, open_limit, "open");
  }
  if (!*opened) {
    co_return AttemptFailure::from_llm_error(call.task, model, opened->error());
  }
  DeltaStream stream = std::move(**opened);
  while (true) {
    auto polled = co_await timeout<std::optional<std::expected<DeltaChunk, llm::LlmError>>>(
        deadline - Clock::now(), stream.next());
    // An item that was ready only after the deadline is refused too.
    if (!polled || Clock::now() >= deadline) {
      co_return timeout_failure(call.task, model, GatewayKind::TotalTimeout, call.attempt_budget,
                                "total");
    }
    std::optional<std::expected<DeltaChunk, llm::LlmError>>& item = *polled;
    if (!item) {
      co_return std::nullopt;
    }
    if (!*item) {
      co_return AttemptFailure::from_llm_error(call.task, model, item->error());
    }
    attempt.take(on_reasoning, std::move(**item));
  }
}

} // namespace

std::string_view as_str(PdeStatus self) {
  switch (self) {
  case PdeStatus::Ok:
    return "ok";
  case PdeStatus::Empty:
    return "empty";
  case PdeStatus::ParseError:
    return "parse_error";
  case PdeStatus::UpstreamError:
    return "upstream_error";
  case PdeStatus::GatewayError:
    break;
  }
  return "gateway_error";
}

PdeStatus status_for_operation(std::span<const AttemptFailure> failures) {
  return split_failures(failures).llm_attempts.empty() ? PdeStatus::GatewayError
                                                       : PdeStatus::UpstreamError;
}

namespace detail {

asio::awaitable<JudgeOutcome> judge_call(AppState state, JudgeCall call,
                                         std::function<bool(std::string_view)> accept,
                                         ReasoningSink on_reasoning) {
  JudgeOutcome out;
  for (const std::string& model : call.chain) {
    const std::string fields =
        std::format("task={} model={}", core::json::debug_str(call.task), model);
    Attempt attempt;
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    std::optional<AttemptFailure> failure =
        co_await run_attempt(state, call, model, on_reasoning, attempt);
    out.reasoning += attempt.reasoning;
    if (failure) {
      log::warn(kTarget, std::format("judge call: attempt failed; next {} error={}", fields,
                                     to_string(*failure)));
      out.failures.push_back(std::move(*failure));
      out.status = status_for_operation(out.failures);
      continue;
    }
    std::optional<core::Value> usage;
    if (attempt.usage) {
      usage = core::Value(core::Json(*attempt.usage));
    }
    std::optional<std::string> generation_id =
        co_await record_generation(state.pool, GenerationRecord{
                                                   .task = call.task,
                                                   .session_id = call.session_id,
                                                   .generation_id = attempt.generation_id,
                                                   .model = attempt.served_model,
                                                   .served_model = attempt.served_model,
                                                   .usage = std::move(usage),
                                               });
    if (llm::byte_bpe::looks_byte_garbled(attempt.content)) {
      // A garble cut short is not worth repairing: it counts as a chain of one that failed.
      if (attempt.finish_reason == "length") {
        log::error(kTarget, "judge call: truncated byte-BPE garble; next " + fields);
        out.failures.push_back(AttemptFailure::from_llm_error(
            call.task, model, llm::LlmError{.value = llm::LlmError::Chain{}}));
        out.status = status_for_operation(out.failures);
        continue;
      }
      log::error(kTarget, "judge call: byte-BPE garbled completion; repaired " + fields);
      attempt.content = llm::byte_bpe::repair_byte_bpe(attempt.content);
    }
    const std::string cleaned = llm::openrouter::clean_response(core::trim(attempt.content));
    const std::string_view text = core::trim(cleaned);
    if (text.empty()) {
      log::warn(kTarget, "judge call: empty reply; next " + fields);
      out.status = PdeStatus::Empty;
      continue;
    }
    if (accept(text)) {
      out.status = PdeStatus::Ok;
      out.raw = std::nullopt;
      out.generation_id = std::move(generation_id);
      co_return out;
    }
    log::warn(kTarget, "judge call: unparseable verdict; next " + fields);
    out.status = PdeStatus::ParseError;
    out.raw = text;
    out.generation_id = std::move(generation_id);
  }
  if (out.status != PdeStatus::ParseError) {
    out.raw = std::nullopt;
    out.generation_id = std::nullopt;
  }
  co_return out;
}

} // namespace detail

} // namespace eros::server::pipeline
