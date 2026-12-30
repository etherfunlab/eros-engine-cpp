// SPDX-License-Identifier: MIT
#include "pipeline/input_filter.hpp"

#include "app_state.hpp"
#include "cancelled.hpp"
#include "dto.hpp"
#include "log.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/output_filter.hpp"
#include "pipeline/signals.hpp"
#include "timeout.hpp"

#include "eros/core/json_read.hpp"
#include "eros/core/text.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/error.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <array>
#include <cstddef>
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

using llm::failure::AttemptFailure;
using llm::openrouter::ChatRequest;
using llm::openrouter::ChatResponse;
using log::kTarget;

constexpr std::string_view TASK = "chat_input_filter";

InputFilterVerdict read_verdict(core::json::JsonReader& reader) {
  constexpr auto FIELDS = std::to_array<std::string_view>({"rewrite", "content", "reason"});
  constexpr std::array<bool, FIELDS.size()> DEFAULTS{true, true, true};
  InputFilterVerdict out;
  dto::read_struct(reader, "struct InputFilterVerdict", FIELDS, DEFAULTS, false,
                   [&](std::size_t i) {
                     if (i == 0) {
                       out.rewrite = reader.read_bool();
                     } else {
                       (i == 1 ? out.content : out.reason) = dto::read_optional_string(reader);
                     }
                   });
  return out;
}

ChatRequest request_for(const llm::model_config::ResolvedInputFilter& filter,
                        const std::string& model, const std::string& payload) {
  ChatRequest req;
  req.model = model;
  req.messages = {
      {.role = "system", .content = filter.filter_prompt},
      {.role = "user", .content = payload},
  };
  req.temperature = static_cast<float>(filter.temperature);
  req.max_tokens = filter.max_tokens;
  req.sampling = filter.sampling;
  req.task = std::string(TASK);
  return req;
}

// The rewrite an answer asks for; none when it keeps the message, after a warning when it is the
// answer that is at fault.
std::optional<InputRewrite> rewrite_of(const ChatResponse& response, std::string_view answer,
                                       const std::string& model,
                                       std::optional<std::string> generation_id) {
  std::optional<InputFilterVerdict> verdict = parse_input_filter_verdict(answer);
  if (!verdict) {
    log::warn(kTarget,
              std::format("input-filter: unparseable verdict; keep original model={}", model));
    return std::nullopt;
  }
  if (!verdict->rewrite) {
    return std::nullopt;
  }
  const std::string asked = std::move(verdict->content).value_or("");
  const std::string_view content = core::trim(asked);
  if (content.empty()) {
    log::warn(
        kTarget,
        std::format("input-filter: rewrite=true but blank content; keep original model={}", model));
    return std::nullopt;
  }
  if (const auto reason = rewrite_content_invalidity(content, response.finish_reason)) {
    log::warn(kTarget, std::format("input-filter: invalid rewrite content; keep original model={} "
                                   "invalidity={}",
                                   model, *reason));
    return std::nullopt;
  }
  if (verdict->reason && core::trim(*verdict->reason).empty()) {
    verdict->reason.reset();
  }
  return InputRewrite{
      .rewritten_text = std::string(content),
      .filter_model = response.model.value_or(model),
      .reason = std::move(verdict->reason),
      .f_generation_id = std::move(generation_id),
  };
}

} // namespace

std::optional<InputFilterVerdict> parse_input_filter_verdict(std::string_view text) {
  return parse_llm_json(text, read_verdict);
}

std::optional<std::string_view>
rewrite_content_invalidity(std::string_view text, const std::optional<std::string>& finish_reason) {
  if (finish_reason == "content_filter") {
    return "content_filter";
  }
  if (refusal_in_head(text)) {
    return "refusal_pattern";
  }
  return std::nullopt;
}

asio::awaitable<InputFilterRun> run_input_filter(AppState state, core::Uuid session_id,
                                                 llm::model_config::ResolvedInputFilter filter,
                                                 std::string recent_transcript,
                                                 std::string raw_input) {
  const std::string payload =
      std::format("[最近对话]\n{}\n\n[用户最新输入]\n{}",
                  core::trim(recent_transcript).empty() ? "（无）" : recent_transcript, raw_input);
  std::vector<std::string> chain{filter.model};
  chain.insert(chain.end(), filter.fallback_model.begin(), filter.fallback_model.end());
  InputFilterRun out;
  for (const std::string& model : chain) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto called = co_await timeout<std::expected<ChatResponse, llm::LlmError>>(
        FILTER_TIMEOUT, state.openrouter->execute(request_for(filter, model, payload)));
    if (!called) {
      log::warn(kTarget, std::format("input-filter: timeout; next model={}", model));
      out.failures.push_back(filter_timeout_failure(std::string(TASK), model));
      continue;
    }
    if (!*called) {
      const llm::LlmError& error = called->error();
      log::warn(kTarget, std::format("input-filter: model error; next model={} error={}", model,
                                     to_string(error)));
      out.failures.push_back(AttemptFailure::from_llm_error(TASK, model, error));
      continue;
    }
    const ChatResponse& response = **called;
    std::optional<std::string> generation_id =
        co_await record_generation(state.pool, GenerationRecord{
                                                   .task = std::string(TASK),
                                                   .session_id = session_id,
                                                   .generation_id = response.generation_id,
                                                   .model = response.model,
                                                   .served_model = response.model,
                                                   .usage = response.usage,
                                               });
    const std::string_view answer = core::trim(response.reply);
    if (answer.empty()) {
      log::warn(kTarget, std::format("input-filter: empty reply; next model={}", model));
      continue;
    }
    out.rewrite = rewrite_of(response, answer, model, std::move(generation_id));
    co_return out;
  }
  co_return out;
}

asio::awaitable<FilteredInput> filter_user_message(AppState state, core::Uuid session_id,
                                                   core::Uuid user_message_id,
                                                   llm::model_config::ResolvedInputFilter filter,
                                                   std::string recent_transcript,
                                                   std::string raw_input) {
  namespace chat = store::repo::chat;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  InputFilterRun run = co_await run_input_filter(
      state, session_id, std::move(filter), std::move(recent_transcript), std::move(raw_input));
  FilteredInput out;
  const SplitFailures split = split_failures(run.failures);
  out.failures = std::move(run.failures);
  if (!out.failures.empty()) {
    const auto written = co_await chat::set_user_llm_failures(state.pool, user_message_id,
                                                              column_of(split.llm_attempts),
                                                              column_of(split.gateway_errors));
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    if (!written) {
      log::warn(kTarget, std::format("input-filter failure audit write failed: {}",
                                     store::to_string(written.error())));
    }
  }
  if (run.rewrite) {
    const auto written = co_await chat::set_user_input_rewrite(
        state.pool, user_message_id, run.rewrite->rewritten_text, run.rewrite->filter_model,
        run.rewrite->reason, run.rewrite->f_generation_id);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    if (written) {
      out.user_text = std::move(run.rewrite->rewritten_text);
    } else {
      log::warn(kTarget, std::format("stream: input-filter rewrite persist failed: {}",
                                     store::to_string(written.error())));
    }
  }
  co_return out;
}

} // namespace eros::server::pipeline
