// SPDX-License-Identifier: MIT
#include "pipeline/video.hpp"

#include "app_state.hpp"
#include "cancelled.hpp"
#include "log.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/image_compose.hpp"
#include "pipeline/output_filter.hpp"
#include "pipeline/signals.hpp"
#include "timeout.hpp"

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/image_events.hpp"
#include "eros/store/repo/video_events.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <array>
#include <chrono>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline::video {

namespace asio = boost::asio;

namespace {

using llm::failure::AttemptFailure;
using llm::failure::GatewayError;
using llm::failure::GatewayKind;
using llm::openrouter::ChatRequest;
using llm::openrouter::ChatResponse;
using llm::openrouter::VisionRequest;
using log::kTarget;
using Answer = std::expected<ChatResponse, llm::LlmError>;

constexpr std::string_view TASK = llm::model_config::VIDEO_PROMPT_COMPOSE_TASK;

// The text under `key`; empty for anything else. The view is into `object`.
std::string_view text_of(const core::Value& object, std::string_view key) {
  if (!object.is_object()) {
    return {};
  }
  const auto found = object.find(key);
  return found != object.end() && found->is_string()
             ? std::string_view(found->get_ref<const std::string&>())
             : std::string_view{};
}

std::string trimmed(std::string_view text) { return std::string(core::trim(text)); }

asio::awaitable<Answer> ask(const VideoJob& job, const std::string& model) {
  if (job.image_url) {
    VisionRequest req;
    req.model = model;
    req.system_prompt = job.c.prompt;
    req.image_url = *job.image_url;
    req.caption = job.payload;
    req.temperature = static_cast<float>(job.c.temperature);
    req.max_tokens = job.c.max_tokens;
    req.sampling = job.c.sampling;
    req.task = std::string(TASK);
    return job.state.openrouter->execute_vision(std::move(req));
  }
  ChatRequest req;
  req.model = model;
  req.messages = {
      {.role = "system", .content = job.c.prompt},
      {.role = "user", .content = job.payload},
  };
  req.temperature = static_cast<float>(job.c.temperature);
  req.max_tokens = job.c.max_tokens;
  req.sampling = job.c.sampling;
  req.task = std::string(TASK);
  return job.state.openrouter->execute(std::move(req));
}

AttemptFailure timeout_failure(const std::string& model, std::chrono::nanoseconds limit) {
  return {
      .value =
          GatewayError{
              .task = std::string(TASK),
              .model = model,
              .kind = GatewayKind::TotalTimeout,
              .message =
                  std::format("no answer within {}s",
                              std::chrono::duration_cast<std::chrono::seconds>(limit).count()),
          },
  };
}

} // namespace

std::string VideoInputs::payload(bool image_attached) const {
  using Section = std::pair<std::string_view, std::string_view>;
  const std::array sections{
      Section{"此刻状态", current_state},
      Section{"亲密", intimacy},
      Section{"她随图说的话", said},
      Section{"配文", caption},
      Section{"对方想看到的", wanted},
      Section{"画面", image_attached ? std::string_view() : std::string_view(picture)},
  };
  std::string out;
  for (const auto& [name, text] : sections) {
    const std::string_view body = core::trim(text);
    if (body.empty()) {
      continue;
    }
    if (!out.empty()) {
      out += "\n\n";
    }
    out += std::format("[{}]\n{}", name, body);
  }
  return out.empty() ? "（无）" : out;
}

core::Value VideoInputs::to_json(bool image_attached) const {
  core::Value out = core::Value::object();
  out["current_state"] = current_state;
  out["intimacy"] = intimacy;
  out["said"] = said;
  out["caption"] = caption;
  out["wanted"] = wanted;
  out["picture"] = image_attached ? "" : picture;
  out["image_attached"] = image_attached;
  return out;
}

asio::awaitable<VideoInputs> gather(store::Pool pool, core::Uuid session_id, std::string said,
                                    core::Value marker, std::optional<std::string> wanted) {
  core::Value composed;
  if (const auto event_id = core::Uuid::parse(text_of(marker, "compose_event_id"))) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    auto inputs = co_await store::repo::image_events::inputs_in_session(std::move(pool), *event_id,
                                                                        session_id);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    if (!inputs) {
      log::warn(kTarget,
                std::format("video-compose: picture inputs read failed session_id={} error={}",
                            session_id.to_string(), store::to_string(inputs.error())));
    } else if (*inputs) {
      composed = std::move(**inputs);
    }
  }
  co_return VideoInputs{
      .current_state = trimmed(text_of(composed, "current_state")),
      .intimacy = trimmed(text_of(composed, "intimacy")),
      .said = trimmed(said),
      .caption = trimmed(text_of(marker, "caption")),
      .wanted = trimmed(wanted.value_or("")),
      .picture = trimmed(text_of(marker, "prompt")),
  };
}

asio::awaitable<void> run(VideoJob job) {
  std::vector<std::string> chain{job.c.model};
  chain.insert(chain.end(), job.c.fallback_model.begin(), job.c.fallback_model.end());
  store::repo::video_events::VideoEventFinish finish{.status = "exhausted"};
  std::vector<AttemptFailure> failures;
  for (const std::string& model : chain) {
    ++finish.attempts;
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto called = co_await timeout<Answer>(job.c.timeout, ask(job, model));
    if (!called || !*called) {
      if (!called) {
        log::warn(kTarget, std::format("video-compose: timeout; next model={}", model));
        failures.push_back(timeout_failure(model, job.c.timeout));
      } else {
        const llm::LlmError& error = called->error();
        log::warn(kTarget, std::format("video-compose: model error; next model={} error={}", model,
                                       to_string(error)));
        failures.push_back(AttemptFailure::from_llm_error(TASK, model, error));
      }
      finish.last_failure = operation_failure_pointer(failures);
      // An earlier model's answer does not describe a chain that ended without one.
      finish.generation_id.reset();
      continue;
    }
    const ChatResponse& response = **called;
    finish.generation_id =
        co_await record_generation(job.state.pool, GenerationRecord{
                                                       .task = std::string(TASK),
                                                       .session_id = job.session_id,
                                                       .generation_id = response.generation_id,
                                                       .model = response.model,
                                                       .served_model = response.model,
                                                       .usage = response.usage,
                                                   });
    const std::string_view text = core::trim(response.reply);
    if (text.empty()) {
      log::warn(kTarget, std::format("video-compose: empty reply; next model={}", model));
      finish.last_failure = "empty";
      continue;
    }
    ComposeReply reply = parse_compose_reply(text);
    if (reply.prompt.empty()) {
      log::warn(kTarget,
                std::format("video-compose: empty prompt after parse; next model={}", model));
      finish.last_failure = "empty_prompt";
      continue;
    }
    finish.status = "ok";
    finish.prompt = std::move(reply.prompt);
    finish.last_failure.reset();
    break;
  }
  const SplitFailures split = split_failures(failures);
  finish.llm_attempts = column_of(split.llm_attempts);
  finish.gateway_errors = column_of(split.gateway_errors);
  const auto finished = co_await store::repo::video_events::finish_if_live(
      job.state.pool, job.session_id, job.job_id, std::move(finish));
  if (!finished) {
    log::warn(kTarget, std::format("video-compose: finish write failed job_id={} error={}",
                                   job.job_id.to_string(), store::to_string(finished.error())));
  } else if (!*finished) {
    log::info(kTarget, std::format("video-compose: the job's row is gone or closed job_id={}",
                                   job.job_id.to_string()));
  }
}

} // namespace eros::server::pipeline::video
