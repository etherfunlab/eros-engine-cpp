// SPDX-License-Identifier: MIT
#include "pipeline/product_answer.hpp"

#include "app_state.hpp"
#include "cancelled.hpp"
#include "log.hpp"
#include "pipeline/burst.hpp"
#include "pipeline/fail_open.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/signals.hpp"
#include "timeout.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/error_handling.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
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
using llm::failure::AttemptFailure;
using llm::failure::GatewayError;
using llm::failure::GatewayKind;
using llm::openrouter::DeltaChunk;
using llm::openrouter::DeltaStream;
using log::kTarget;
using Clock = std::chrono::steady_clock;

// What the chain has given so far.
struct Answer {
  std::string message_id;
  std::string text;
  bool truncated = false;
  // Of the last model that answered.
  std::optional<core::Value> usage;
  std::optional<std::string> generation_id;
  std::optional<std::string> served_model;
  std::vector<AttemptFailure> failures;
};

llm::openrouter::ChatRequest request_of(const ProductQuestion& in) {
  llm::openrouter::ChatRequest out;
  out.messages.push_back({.role = "system", .content = in.config.answer_prompt});
  out.messages.push_back({
      .role = "user",
      .content = in.recent.empty()
                     ? std::format("[用户提问]\n{}", in.question)
                     : std::format("[最近产品咨询]\n{}\n\n[用户提问]\n{}", in.recent, in.question),
  });
  out.temperature = static_cast<float>(in.config.temperature);
  out.max_tokens = in.config.max_tokens;
  out.sampling = in.config.sampling;
  out.task = std::string(PRODUCT_QA_TASK);
  return out;
}

// The generation `answer` names, recorded.
asio::awaitable<std::optional<std::string>> record(const ProductQuestion& in,
                                                   const Answer& answer) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await record_generation(in.state.pool, GenerationRecord{
                                                          .task = std::string(PRODUCT_QA_TASK),
                                                          .session_id = in.session_id,
                                                          .generation_id = answer.generation_id,
                                                          .model = answer.served_model,
                                                          .served_model = answer.served_model,
                                                          .usage = answer.usage,
                                                      });
}

// Streams `model`'s answer into `answer`. What fails is added to its failures, and cuts the text
// short when there is some.
asio::awaitable<void> ask(const ProductQuestion& in, const FrameSink& sink,
                          const llm::openrouter::ChatRequest& request, const std::string& model,
                          Answer& answer) {
  const auto fail = [&answer](AttemptFailure failure) {
    answer.failures.push_back(std::move(failure));
    answer.truncated = !answer.text.empty();
  };
  const std::string task(PRODUCT_QA_TASK);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto opened = co_await timeout<std::expected<DeltaStream, llm::LlmError>>(
      STREAM_OPEN_TIMEOUT, in.state.openrouter->execute_stream_as(request, model));
  if (!opened) {
    log::warn(kTarget, std::format("product_qa: open timeout model={}", model));
    fail(stream_open_timed_out(task, model));
    co_return;
  }
  if (!*opened) {
    log::warn(kTarget, std::format("product_qa: open stream failed model={} error={}", model,
                                   to_string(opened->error())));
    fail(AttemptFailure::from_llm_error(task, model, opened->error()));
    co_return;
  }
  DeltaStream stream = std::move(**opened);
  const Clock::time_point deadline = Clock::now() + STREAM_TOTAL_TIMEOUT;
  while (true) {
    auto polled = co_await timeout<std::optional<std::expected<DeltaChunk, llm::LlmError>>>(
        deadline - Clock::now(), stream.next());
    if (!polled) {
      log::warn(kTarget, std::format("product_qa: total timeout model={}", model));
      fail(stream_total_timed_out(task, model));
      co_return;
    }
    std::optional<std::expected<DeltaChunk, llm::LlmError>>& item = *polled;
    if (!item) {
      co_return;
    }
    if (!*item) {
      log::warn(kTarget, std::format("product_qa: mid-stream error model={} error={}", model,
                                     to_string(item->error())));
      fail(AttemptFailure::from_llm_error(task, model, item->error()));
      co_return;
    }
    DeltaChunk& chunk = **item;
    if (chunk.usage) {
      answer.usage = core::Value(core::Json(*chunk.usage));
    }
    if (chunk.generation_id) {
      answer.generation_id = std::move(chunk.generation_id);
    }
    if (chunk.model) {
      answer.served_model = std::move(chunk.model);
    }
    if (chunk.content) {
      answer.text += *chunk.content;
      sink(ProtocolFrame::Delta{.message_id = answer.message_id,
                                .content = std::move(*chunk.content)});
    }
    if (chunk.finish_reason == "length" || chunk.finish_reason == "content_filter") {
      answer.truncated = true;
    }
  }
}

} // namespace

asio::awaitable<void> answer_product_question(ProductQuestion in, FrameSink sink) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await write_or_warn(chat::mark_user_message_product_qa(in.state.pool, in.user_message_id),
                         "product_qa mark");
  const core::Uuid id = new_ulid();
  Answer answer;
  answer.message_id = ulid_string(id);
  sink(ProtocolFrame::Meta{.message_id = answer.message_id,
                           .action_type = FrameActionType::ProductQa});

  const llm::openrouter::ChatRequest request = request_of(in);
  std::vector<std::string> chain{in.config.model};
  chain.insert(chain.end(), in.config.fallback_model.begin(), in.config.fallback_model.end());
  for (const std::string& model : chain) {
    if (answer.generation_id) {
      // The model before this one answered with no text, and was paid for it.
      static_cast<void>(co_await record(in, answer));
    }
    answer.usage = std::nullopt;
    answer.generation_id = std::nullopt;
    answer.served_model = std::nullopt;
    answer.truncated = false;
    co_await ask(in, sink, request, model, answer);
    if (!answer.text.empty()) {
      break;
    }
  }
  if (answer.generation_id) {
    answer.generation_id = co_await record(in, answer);
  }

  if (answer.text.empty()) {
    auto phrase =
        co_await store::repo::error_handling::pick_chat_stream_fallback_phrase(in.state.pool);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    if (!phrase || !*phrase) {
      ProtocolFrame frame = chain_failed(answer.failures);
      auto& error = std::get<ProtocolFrame::Error>(frame.value);
      error.message = "product_qa generation failed on all candidates";
      error.user_message = "服务暂时不可用，请稍后再试";
      sink(std::move(frame));
      co_return;
    }
    answer.failures.push_back({
        .value =
            GatewayError{
                .task = std::string(PRODUCT_QA_TASK),
                .kind = GatewayKind::ChainExhausted,
                .message = std::format("all {} candidates failed", chain.size()),
            },
    });
    // The phrase is no model's, so the message names no generation and no usage.
    answer.text = std::move(**phrase);
    answer.truncated = false;
    answer.usage = std::nullopt;
    answer.generation_id = std::nullopt;
    sink(ProtocolFrame::Delta{.message_id = answer.message_id, .content = answer.text});
  }

  const SplitFailures own = split_failures(answer.failures);
  co_await write_or_warn(chat::insert_product_qa_assistant_message(
                             in.state.pool, in.session_id, in.user_message_id, id, answer.text,
                             answer.generation_id, answer.truncated, column_of(own.llm_attempts),
                             column_of(own.gateway_errors)),
                         "product_qa persist");
  sink(ProtocolFrame::Done{
      .message_id = answer.message_id,
      .truncated = answer.truncated,
      .usage =
          filter_usage_keys(std::move(answer.usage), in.state.config->openrouter_usage_hidden_keys),
      .generation_id = answer.generation_id,
  });

  std::vector<AttemptFailure> failures = std::move(in.failures);
  failures.insert(failures.end(), std::make_move_iterator(answer.failures.begin()),
                  std::make_move_iterator(answer.failures.end()));
  SplitFailures split = split_failures(failures);
  sink(ProtocolFrame::Final{
      .tier = std::move(in.tier),
      .llm_attempts = std::move(split.llm_attempts),
      .gateway_errors = std::move(split.gateway_errors),
  });
}

} // namespace eros::server::pipeline
