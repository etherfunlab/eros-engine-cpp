// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/reasoning_call.rs`: a streamed judge call. It walks a chain of models, hands
// each model's reasoning on as it arrives, and parses the content once its stream has ended. The
// judge of a turn and the group director both run on it.

#include "app_state.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline {

// How a judge run ended: the `status` column of its audit row.
enum class PdeStatus : std::uint8_t { Ok, Empty, ParseError, UpstreamError, GatewayError };

std::string_view as_str(PdeStatus self);

// `PdeStatus::for_operation`: what the failures of a whole run say of it. A provider's failure
// anywhere in it wins over the gateway's own.
PdeStatus status_for_operation(std::span<const llm::failure::AttemptFailure> failures);

struct JudgeCall {
  std::string task;
  std::optional<core::Uuid> session_id;
  // The primary model, then the fallbacks, already cut to `retry_depth`.
  std::vector<std::string> chain;
  std::string system;
  std::string user;
  float temperature = 0.0F;
  std::uint32_t max_tokens = 0;
  llm::model_config::Sampling sampling;
  std::optional<core::Value> response_format;
  // The longest wait for a stream to open, itself bounded by `attempt_budget`.
  std::chrono::steady_clock::duration open_cap{};
  // One attempt, from its start to the end of its stream.
  std::chrono::steady_clock::duration attempt_budget{};
};

// A judge run without its verdict.
struct JudgeOutcome {
  PdeStatus status = PdeStatus::GatewayError;
  // The last unparseable content, on `ParseError`.
  std::optional<std::string> raw;
  // Every attempt's reasoning, concatenated.
  std::string reasoning;
  // The `engine.llm_generations` key of the attempt that served, or of the one `raw` is from.
  std::optional<std::string> generation_id;
  // Every failed attempt, for the audit row's two columns and the turn's `final` frame.
  std::vector<llm::failure::AttemptFailure> failures;
};

template <class V> struct JudgeRun : JudgeOutcome {
  // Set on `Ok` only.
  std::optional<V> verdict;
};

// Where the reasoning goes, piece by piece. What it throws ends the call.
using ReasoningSink = std::function<void(std::string)>;

namespace detail {

// The call, with `accept` for its parser: whether a cleaned, non-empty answer is a verdict.
boost::asio::awaitable<JudgeOutcome> judge_call(AppState state, JudgeCall call,
                                                std::function<bool(std::string_view)> accept,
                                                ReasoningSink on_reasoning);

} // namespace detail

// `reasoning_call`: tries each model of the chain until `parse` reads a verdict from one's answer.
// A model that fails, exceeds its time, answers nothing or answers what `parse` does not take gives
// way to the next. Every attempt that did not fail is recorded as a generation. A cancelled call
// throws `operation_aborted`. Runs on a strand.
template <class V>
boost::asio::awaitable<JudgeRun<V>> reasoning_call(AppState state, JudgeCall call,
                                                   std::optional<V> (*parse)(std::string_view),
                                                   ReasoningSink on_reasoning) {
  std::optional<V> verdict;
  std::function<bool(std::string_view)> accept = [&verdict, parse](std::string_view text) {
    verdict = parse(text);
    return verdict.has_value();
  };
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  JudgeOutcome outcome = co_await detail::judge_call(std::move(state), std::move(call),
                                                     std::move(accept), std::move(on_reasoning));
  co_return JudgeRun<V>{std::move(outcome), std::move(verdict)};
}

} // namespace eros::server::pipeline
