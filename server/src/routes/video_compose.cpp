// SPDX-License-Identifier: MIT
#include "routes/video_compose.hpp"

#include "app_state.hpp"
#include "cancelled.hpp"
#include "dto.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/rejection.hpp"
#include "http/response.hpp"
#include "http/router.hpp"
#include "pipeline/video.hpp"
#include "routes/companion_stream.hpp"
#include "routes/image_edit.hpp"
#include "routes/owned.hpp"
#include "routes/router.hpp"
#include "task.hpp"

#include "eros/core/base64.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/repo/video_events.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/beast/http/verb.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
namespace repo = store::repo::video_events;
using core::json::JsonReader;
using core::json::StructWriter;
using llm::model_config::VIDEO_PROMPT_COMPOSE_TASK;

// How long past the chain's longest run a job is still read as running.
constexpr std::chrono::seconds ABANDONED_GRACE{60};

struct VideoComposeRequest {
  // The picture as it was drawn, which the provider fetches.
  std::optional<std::string> image_url;
  // What the user wants to see happen.
  std::optional<std::string> content;
};

VideoComposeRequest read_video_compose_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 2> kFields{"image_url", "content"};
  static constexpr std::array kDefaults{true, true};
  VideoComposeRequest out;
  dto::read_struct(reader, "struct VideoComposeRequest", kFields, kDefaults, false,
                   [&](std::size_t i) {
                     (i == 0 ? out.image_url : out.content) = dto::read_optional_string(reader);
                   });
  return out;
}

std::expected<void, AppError> validate(const VideoComposeRequest& req) {
  if (req.image_url && !image_url_is_valid(*req.image_url)) {
    return std::unexpected(
        AppError::unprocessable("image_url must be an absolute http(s) URL with a host"));
  }
  if (req.content && core::char_count(core::trim(*req.content)) > MAX_CONTENT_CHARS) {
    return std::unexpected(AppError::unprocessable(
        std::format("content must be at most {} chars", MAX_CONTENT_CHARS)));
  }
  return {};
}

AppError not_configured() {
  return AppError::not_implemented(
      std::format("[tasks.{}] is not configured on this deployment", VIDEO_PROMPT_COMPOSE_TASK));
}

// The job itself, which holds its slot until it ends.
asio::awaitable<void> run_job(StreamSlotGuard /*slot*/, pipeline::video::VideoJob job) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await pipeline::video::run(std::move(job));
}

// Starts the job and gives its id.
asio::awaitable<std::expected<core::Uuid, AppError>> start(AppState state, core::Uuid session_id,
                                                           core::Uuid message_id,
                                                           core::Uuid user_id,
                                                           VideoComposeRequest req) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto turn = co_await image_turn(state, session_id, message_id, user_id);
  if (!turn) {
    co_return std::unexpected(std::move(turn.error()));
  }
  if (auto valid = validate(req); !valid) {
    co_return std::unexpected(std::move(valid.error()));
  }
  // Not by resolving it: that moves the cursor of a round robin, which a refusal must not.
  if (!state.model_config->has_task(VIDEO_PROMPT_COMPOSE_TASK)) {
    co_return std::unexpected(not_configured());
  }
  auto slot = state.stream_slots->try_acquire(user_id, CONCURRENT_STREAMS_PER_USER);
  if (!slot) {
    co_return std::unexpected(AppError::too_many_requests("per-user in-flight cap reached"));
  }
  auto config = state.model_config->resolve_video_prompt_compose();
  if (!config) {
    co_return std::unexpected(not_configured());
  }
  const pipeline::video::VideoInputs inputs =
      co_await pipeline::video::gather(state.pool, session_id, std::move(turn->message.content),
                                       std::move(turn->marker), std::move(req.content));
  const bool attached = req.image_url.has_value();
  // The session may have been archived, or its user erased, since it was looked at.
  const auto job_id = co_await repo::insert_pending_if_live(state.pool, session_id, message_id,
                                                            inputs.to_json(attached));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!job_id) {
    co_return std::unexpected(AppError::sqlx(job_id.error()));
  }
  if (!*job_id) {
    co_return std::unexpected(AppError::not_found("session not found"));
  }
  const auto executor = co_await asio::this_coro::executor;
  spawn(executor, run_job(std::move(*slot), pipeline::video::VideoJob{
                                                .state = state,
                                                .c = std::move(*config),
                                                .session_id = session_id,
                                                .job_id = **job_id,
                                                .payload = inputs.payload(attached),
                                                .image_url = std::move(req.image_url),
                                            }));
  co_return **job_id;
}

asio::awaitable<http::Response> start_video_compose(AppState state, http::Request request) {
  const auto ids = http::path_uuids(request, "session_id", "message_id");
  if (!ids) {
    co_return http::rejection_response(ids.error());
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto body = co_await http::json_body(request);
  if (!body) {
    co_return http::rejection_response(body.error());
  }
  auto req = http::decode_json(*body, read_video_compose_request);
  if (!req) {
    co_return http::rejection_response(req.error());
  }
  const auto job_id = co_await start(std::move(state), ids->first, ids->second, caller_of(request),
                                     std::move(*req));
  if (!job_id) {
    co_return into_response(job_id.error());
  }
  StructWriter w;
  w.begin_object()
      .field("job_id")
      .value(job_id->to_string())
      .field("status")
      .value("pending")
      .end_object();
  co_return http::json_response(202, std::move(w).text());
}

asio::awaitable<http::Response> get_video_compose(AppState state, http::Request request) {
  const auto ids = http::path_uuids(request, "session_id", "message_id", "job_id");
  if (!ids) {
    co_return http::rejection_response(ids.error());
  }
  const auto [session_id, message_id, job_id] = *ids;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto turn = co_await image_turn(state, session_id, message_id, caller_of(request));
  if (!turn) {
    co_return into_response(turn.error());
  }
  const auto budget = state.model_config->video_prompt_compose_budget();
  if (!budget) {
    co_return into_response(not_configured());
  }
  const auto job = co_await repo::get(state.pool, job_id, message_id);
  if (!job) {
    co_return into_response(AppError::sqlx(job.error()));
  }
  if (!*job) {
    co_return into_response(AppError::not_found("no such job"));
  }
  co_return http::json_response(200, job_view(**job, *budget, core::utc_now()));
}

} // namespace

std::string job_view(const repo::VideoEvent& job, std::chrono::nanoseconds budget,
                     core::Timestamp now) {
  const auto limit =
      std::chrono::duration_cast<std::chrono::microseconds>(budget + ABANDONED_GRACE);
  std::string_view status = "failed";
  std::optional<std::string> prompt;
  std::optional<std::string> error;
  if (job.status == "ok") {
    status = "ok";
    if (job.prompt) {
      prompt = core::base64::encode(*job.prompt, core::base64::STANDARD);
    }
  } else if (job.status != "pending") {
    error = job.last_failure.value_or("exhausted");
  } else if (now - job.created_at > core::Duration::microseconds(limit.count())) {
    error = "abandoned";
  } else {
    status = "pending";
  }
  StructWriter w;
  w.begin_object()
      .field("job_id")
      .value(job.id.to_string())
      .field("status")
      .value(status)
      .skip_if(!prompt)
      .field("prompt")
      .value(prompt)
      .skip_if(!error)
      .field("error")
      .value(error)
      .field("created_at")
      .value(core::format_rfc3339(job.created_at))
      .skip_if(!job.finished_at)
      .field("finished_at")
      .value(job.finished_at ? core::format_rfc3339(*job.finished_at) : std::string{})
      .end_object();
  return std::move(w).text();
}

void video_compose(http::Router& router, const AppState& state) {
  using boost::beast::http::verb;
  router.add(
      verb::post, "/v2/comp/session/{session_id}/message/{message_id}/video/compose",
      [state](http::Request request) { return start_video_compose(state, std::move(request)); },
      authenticated(state));
  router.add(
      verb::get, "/v2/comp/session/{session_id}/message/{message_id}/video/compose/{job_id}",
      [state](http::Request request) { return get_video_compose(state, std::move(request)); },
      authenticated(state));
}

} // namespace eros::server::routes
