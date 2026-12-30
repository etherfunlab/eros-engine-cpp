// SPDX-License-Identifier: MIT
#include "pipeline/vision.hpp"

#include "app_state.hpp"
#include "cancelled.hpp"
#include "dto.hpp"
#include "log.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/output_filter.hpp"
#include "pipeline/signals.hpp"
#include "pipeline/turn.hpp"
#include "timeout.hpp"

#include "eros/core/json.hpp"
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
#include "eros/store/repo/image_events.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <array>
#include <chrono>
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

namespace image_events = store::repo::image_events;
using llm::failure::AttemptFailure;
using llm::openrouter::ChatResponse;
using llm::openrouter::VisionRequest;
using log::kTarget;

constexpr std::string_view TASK = "chat_vision";
// How long the turn waits for its audit row, as `record_generation` does for its own.
constexpr std::chrono::seconds AUDIT_WRITE_TIMEOUT{2};

ImageVision read_vision(core::json::JsonReader& reader) {
  constexpr auto FIELDS =
      std::to_array<std::string_view>({"description", "ocr_text", "people", "scene"});
  constexpr std::array<bool, FIELDS.size()> DEFAULTS{false, true, true, true};
  ImageVision out;
  bool described = false;
  dto::read_struct(reader, "struct ImageVision", FIELDS, DEFAULTS, false, [&](std::size_t i) {
    switch (i) {
    case 0:
      out.description = reader.read_string();
      described = true;
      break;
    case 1:
      out.ocr_text = dto::read_optional_string(reader);
      break;
    case 2:
      out.people = dto::read_optional_string(reader);
      break;
    default:
      out.scene = dto::read_optional_string(reader);
      break;
    }
  });
  if (!described) {
    reader.missing_field("description");
  }
  return out;
}

core::Value value_of(const std::optional<std::string>& text) {
  return text ? core::Value(*text) : core::Value();
}

core::Value value_of(const ImageVision& vision) {
  core::Value out = core::Value::object();
  out["description"] = vision.description;
  out["ocr_text"] = value_of(vision.ocr_text);
  out["people"] = value_of(vision.people);
  out["scene"] = value_of(vision.scene);
  return out;
}

VisionRequest request_for(const llm::model_config::ResolvedVision& config, const std::string& model,
                          const std::string& image_url, std::string_view caption) {
  VisionRequest req;
  req.model = model;
  req.system_prompt = config.describe_prompt;
  req.image_url = image_url;
  if (!caption.empty()) {
    req.caption = std::string(caption);
  }
  req.temperature = static_cast<float>(config.temperature);
  req.max_tokens = config.max_tokens;
  req.sampling = config.sampling;
  return req;
}

// Reads an answer into `run`: its outcome, or why there is none.
void take_answer(const ChatResponse& response, const std::string& model,
                 std::optional<std::string> generation_id, VisionRun& run) {
  const auto refuse = [&](std::string_view reason) {
    run.last_failure = reason;
    run.last_generation_id = std::move(generation_id);
  };
  const std::string_view answer = core::trim(response.reply);
  if (answer.empty()) {
    log::warn(kTarget, std::format("chat_vision: empty reply; next model={}", model));
    refuse("empty");
    return;
  }
  const std::optional<ImageVision> vision = parse_image_vision(answer);
  if (!vision) {
    log::warn(kTarget, std::format("chat_vision: unparseable describe JSON; next model={}", model));
    refuse("unparseable");
    return;
  }
  if (const auto reason = image_vision_invalidity(*vision, response.finish_reason)) {
    log::warn(kTarget, std::format("chat_vision: invalid describe; next model={} invalidity={}",
                                   model, *reason));
    refuse(*reason);
    return;
  }
  run.outcome = VisionOutcome{
      .vision = value_of(*vision),
      .vision_model = response.model.value_or(model),
      .v_generation_id = std::move(generation_id),
  };
  run.last_failure.reset();
  run.last_generation_id.reset();
}

} // namespace

std::optional<ImageVision> parse_image_vision(std::string_view text) {
  return parse_llm_json(text, read_vision);
}

std::optional<std::string_view>
image_vision_invalidity(const ImageVision& vision,
                        const std::optional<std::string>& finish_reason) {
  if (finish_reason == "content_filter") {
    return "content_filter";
  }
  if (core::trim(vision.description).empty()) {
    return "blank_description";
  }
  if (refusal_in_head(vision.description)) {
    return "refusal_pattern";
  }
  return std::nullopt;
}

asio::awaitable<VisionRun> run_vision(AppState state, core::Uuid session_id,
                                      llm::model_config::ResolvedVision config,
                                      std::string image_url, std::string caption) {
  std::vector<std::string> chain{config.model};
  chain.insert(chain.end(), config.fallback_model.begin(), config.fallback_model.end());
  VisionRun out;
  for (const std::string& model : chain) {
    ++out.attempts;
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto called = co_await timeout<std::expected<ChatResponse, llm::LlmError>>(
        FILTER_TIMEOUT, state.openrouter->execute_vision(
                            request_for(config, model, image_url, core::trim(caption))));
    if (!called || !*called) {
      if (!called) {
        log::warn(kTarget, std::format("chat_vision: timeout; next model={}", model));
        out.failures.push_back(filter_timeout_failure(std::string(TASK), model));
      } else {
        const llm::LlmError& error = called->error();
        log::warn(kTarget, std::format("chat_vision: model error; next model={} error={}", model,
                                       to_string(error)));
        out.failures.push_back(AttemptFailure::from_llm_error(TASK, model, error));
      }
      out.last_failure = operation_failure_pointer(out.failures);
      out.last_generation_id.reset();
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
    take_answer(response, model, std::move(generation_id), out);
    if (out.outcome) {
      break;
    }
  }
  co_return out;
}

asio::awaitable<turn::UserImage> describe_picture(AppState state, PictureMessage message) {
  std::optional<llm::model_config::ResolvedVision> config = state.model_config->resolve_vision();
  VisionRun run;
  std::string status = "not_configured";
  if (config) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    run = co_await run_vision(state, message.session_id, std::move(*config), message.image_url,
                              message.caption);
    status = run.outcome ? "ok" : "exhausted";
  }
  const SplitFailures split = split_failures(run.failures);
  image_events::ChatVisionEventInsert event{
      .user_id = message.user_id,
      .session_id = message.session_id,
      .message_id = message.user_message_id,
      .status = std::move(status),
      .image_url = std::move(message.image_url),
      .generation_id = run.last_generation_id,
      .attempts = run.attempts,
      .llm_attempts = column_of(split.llm_attempts),
      .gateway_errors = column_of(split.gateway_errors),
  };
  if (run.last_failure) {
    event.last_failure = std::string(*run.last_failure);
  }

  turn::UserImage out;
  if (run.outcome) {
    event.vision = run.outcome->vision;
    event.generation_id = run.outcome->v_generation_id;
    const auto stored = co_await store::repo::chat::set_user_image_vision(
        state.pool, message.user_message_id, run.outcome->vision, run.outcome->vision_model,
        run.outcome->v_generation_id);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    if (stored) {
      out.described = std::move(run.outcome->vision);
    } else {
      log::warn(kTarget, std::format("stream: chat_vision metadata persist failed: {}",
                                     store::to_string(stored.error())));
    }
  }

  const auto recorded =
      co_await timeout(AUDIT_WRITE_TIMEOUT, image_events::record(state.pool, std::move(event)));
  if (!recorded) {
    log::warn(kTarget, "chat_vision_events: audit write timed out");
  } else if (!*recorded) {
    log::warn(kTarget, std::format("chat_vision_events: audit write failed error={}",
                                   store::to_string(recorded->error())));
  }
  co_return out;
}

} // namespace eros::server::pipeline
