// SPDX-License-Identifier: MIT
#include "routes/persona.hpp"

#include "app_state.hpp"
#include "byoc.hpp"
#include "cancelled.hpp"
#include "config/env.hpp"
#include "dto.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/rejection.hpp"
#include "http/response.hpp"
#include "http/router.hpp"
#include "http/sse.hpp"
#include "log.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/image_compose.hpp"
#include "pipeline/output_filter.hpp"
#include "pipeline/signals.hpp"
#include "routes/companion_stream.hpp"
#include "routes/router.hpp"
#include "timeout.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/text.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/repo/image_events.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/verb.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
using core::json::JsonReader;
using core::json::StructWriter;
using llm::failure::AttemptFailure;
using llm::failure::GatewayError;
using llm::failure::GatewayKind;
using llm::openrouter::ChatRequest;
using llm::openrouter::DeltaChunk;
using llm::openrouter::DeltaStream;
using log::kTarget;
using store::repo::image_events::ImageComposeEventInsert;
using Clock = std::chrono::steady_clock;

constexpr std::string_view TASK = "chat_image_prompt_compose";
constexpr std::size_t MAX_SCENE_CHARS = 8192;

struct ComposeRequest {
  std::string content;
  std::optional<std::string> scene;
  std::optional<llm::model_config::StyleKey> style;
  std::optional<std::string> aspect_ratio;
  std::optional<std::string> prompt_variant;
  bool stream = true;
  // The sealed card of a BYOC instance.
  std::optional<std::string> character;
};

ComposeRequest read_compose_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 7> kFields{
      "content", "scene", "style", "aspect_ratio", "prompt_variant", "stream", "character",
  };
  static constexpr std::array kDefaults{false, true, true, true, true, true, true};
  ComposeRequest out;
  bool named = false;
  dto::read_struct(reader, "struct ComposeRequest", kFields, kDefaults, false, [&](std::size_t i) {
    switch (i) {
    case 0:
      named = true;
      out.content = reader.read_string();
      break;
    case 1:
      out.scene = dto::read_optional_string(reader);
      break;
    case 2:
      out.style = read_optional_style(reader);
      break;
    case 3:
      out.aspect_ratio = dto::read_optional_string(reader);
      break;
    case 4:
      out.prompt_variant = dto::read_optional_string(reader);
      break;
    case 5:
      out.stream = reader.read_bool();
      break;
    default:
      out.character = dto::read_optional_string(reader);
      break;
    }
  });
  if (!named) {
    reader.missing_field("content");
  }
  return out;
}

AppError pre(unsigned status, std::string_view code, std::string message,
             std::string user_message) {
  return AppError::stream_pre({
      .status = status,
      .code = code,
      .message = std::move(message),
      .user_message = std::move(user_message),
      .original_user_message_id = std::nullopt,
  });
}

std::expected<void, AppError> validate(const ComposeRequest& req) {
  const auto refuse = [](std::string message, std::string user_message) {
    return std::unexpected(pre(422, "unprocessable", std::move(message), std::move(user_message)));
  };
  if (core::trim(req.content).empty()) {
    return refuse("content must not be blank", "请输入内容");
  }
  if (core::char_count(req.content) > MAX_CONTENT_CHARS) {
    return refuse("content exceeds 4096 chars", "内容过长，请缩短后重试");
  }
  if (req.scene && core::char_count(*req.scene) > MAX_SCENE_CHARS) {
    return refuse("scene exceeds 8192 chars", "场景过长，请缩短后重试");
  }
  if (req.aspect_ratio && !aspect_ratio_supported(*req.aspect_ratio)) {
    return refuse("unsupported aspect_ratio", "不支持的画幅比例");
  }
  return {};
}

// What a request needs once its checks are passed. The slot is held until the answer is done, or
// its client has gone.
struct Compose {
  AppState state;
  StreamSlotGuard slot;
  core::Uuid user_id;
  core::Uuid instance_id;
  core::CompanionPersona persona;
  llm::model_config::ResolvedImagePromptCompose resolved;
  pipeline::ComposeSlots slots;

  // The audit row, up to how the call ended. `source` names the mode.
  [[nodiscard]] ImageComposeEventInsert event(std::string source, std::string status,
                                              std::int16_t attempts,
                                              std::span<const AttemptFailure> failures) const {
    const pipeline::SplitFailures split = pipeline::split_failures(failures);
    return {
        .source = std::move(source),
        .user_id = user_id,
        .instance_id = instance_id,
        .status = std::move(status),
        .inputs = pipeline::compose_inputs_json(persona, slots),
        .variant = resolved.variant_key,
        .attempts = attempts,
        .llm_attempts = pipeline::column_of(split.llm_attempts),
        .gateway_errors = pipeline::column_of(split.gateway_errors),
    };
  }
};

asio::awaitable<std::expected<Compose, AppError>> checked(AppState state,
                                                          boost::beast::http::request_header<> head,
                                                          core::Uuid instance_id,
                                                          core::Uuid user_id, ComposeRequest req) {
  // A card is taken from the deployment's own server alone, which is looked at first.
  if (req.character) {
    if (auto key = byoc::admit(state.config->keys(config::Gate::Byoc), head); !key) {
      co_return std::unexpected(std::move(key.error()));
    }
  }
  if (auto valid = validate(req); !valid) {
    co_return std::unexpected(std::move(valid.error()));
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto loaded = co_await byoc::load_instance(state, instance_id);
  if (!loaded) {
    co_return std::unexpected(std::move(loaded.error()));
  }
  if (!*loaded) {
    co_return std::unexpected(AppError::not_found("instance not found"));
  }
  // The owner before the card: one for another user's instance is never opened.
  if ((*loaded)->owner_uid() != user_id) {
    co_return std::unexpected(
        pre(403, "instance_forbidden", "instance not owned by JWT user", "无权访问该角色"));
  }
  auto persona = std::move(**loaded).into_persona(req.character);
  if (!persona) {
    co_return std::unexpected(std::move(persona.error()));
  }
  // Not by resolving it: that moves the cursor of a round robin, which a refusal must not.
  if (!state.model_config->has_task(TASK)) {
    co_return std::unexpected(
        pre(501, "compose_disabled",
            "[tasks.chat_image_prompt_compose] is not configured on this deployment",
            "该服务未启用图片提示词合成"));
  }
  auto slot = state.stream_slots->try_acquire(user_id, CONCURRENT_STREAMS_PER_USER);
  if (!slot) {
    co_return std::unexpected(
        pre(429, "rate_limited", "per-user stream cap reached", "请求过多，请稍后再试"));
  }
  // The task is there.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  auto resolved = state.model_config->resolve_image_prompt_compose(req.prompt_variant).value();
  co_return Compose{
      .state = std::move(state),
      .slot = std::move(*slot),
      .user_id = user_id,
      .instance_id = instance_id,
      .persona = std::move(*persona),
      .resolved = std::move(resolved),
      .slots =
          {
              .recent_scene = std::string(
                  core::trim(req.scene ? std::string_view(*req.scene) : std::string_view())),
              .latest_user_msg = std::string(core::trim(req.content)),
              .style = req.style.value_or(llm::model_config::StyleKey::Realistic),
              .aspect_ratio = std::move(req.aspect_ratio),
          },
  };
}

// `ComposeResponse`, which the `done` frame carries too.
struct ComposeResponse {
  // The whole prompt for a painter: the style's preset, her appearance and the subject.
  std::string composed_prompt;
  // What the composer wrote.
  std::string subject;
  std::optional<std::string> caption;
  std::string model;
  std::optional<std::string> generation_id;
};

void write_fields(StructWriter& w, const ComposeResponse& response) {
  w.field("composed_prompt")
      .value(response.composed_prompt)
      .field("subject")
      .value(response.subject)
      .field("caption")
      .value(response.caption)
      .field("model")
      .value(response.model)
      .field("generation_id")
      .value(response.generation_id);
}

// `stream: false`: the whole answer at once.
asio::awaitable<http::Response> answer_whole(Compose compose) {
  const std::string source = "compose_endpoint";
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  pipeline::ComposeRun run = co_await pipeline::run_image_prompt_compose(
      compose.state, std::nullopt, compose.resolved,
      pipeline::render_compose_payload(compose.persona, compose.slots), std::string(TASK));
  if (!run.outcome) {
    ImageComposeEventInsert event = compose.event(source, "exhausted", run.attempts, run.failures);
    event.generation_id = run.last_generation_id;
    event.last_failure = run.last_failure;
    co_await pipeline::record_compose_event(compose.state.pool, std::move(event));
    co_return into_response(compose_chain_exhausted(run.failures, run.last_failure, TASK));
  }
  ComposeResponse response{
      .composed_prompt =
          pipeline::compose_image_prompt(compose.slots.style, compose.persona, run.outcome->prompt),
      .subject = std::move(run.outcome->prompt),
      .caption = std::move(run.outcome->caption),
      .model = std::move(run.outcome->model),
      .generation_id = std::move(run.outcome->generation_id),
  };
  ImageComposeEventInsert event = compose.event(source, "ok", run.attempts, run.failures);
  event.subject = response.subject;
  event.caption = response.caption;
  event.composed_prompt = response.composed_prompt;
  event.generation_id = response.generation_id;
  co_await pipeline::record_compose_event(compose.state.pool, std::move(event));
  StructWriter w;
  w.begin_object();
  write_fields(w, response);
  w.end_object();
  co_return http::json_response(200, std::move(w).text());
}

// What a streamed call says of itself on the way: enough to find what it cost.
struct Evidence {
  std::optional<std::string> served_model;
  std::optional<std::string> generation_id;
  std::optional<llm::openrouter::UsageBlock> usage;

  void take(DeltaChunk& chunk) {
    if (chunk.model) {
      served_model = std::move(chunk.model);
    }
    if (chunk.generation_id) {
      generation_id = std::move(chunk.generation_id);
    }
    if (chunk.usage) {
      usage = chunk.usage;
    }
  }
  [[nodiscard]] bool any() const { return served_model || generation_id || usage; }
};

// `record_generation` of a streamed call.
asio::awaitable<std::optional<std::string>> record_evidence(AppState state, Evidence evidence) {
  std::optional<core::Value> usage;
  if (evidence.usage) {
    usage = core::Value(core::Json(*evidence.usage));
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await pipeline::record_generation(state.pool,
                                                 pipeline::GenerationRecord{
                                                     .task = std::string(TASK),
                                                     .session_id = std::nullopt,
                                                     .generation_id = evidence.generation_id,
                                                     .model = evidence.served_model,
                                                     .served_model = evidence.served_model,
                                                     .usage = std::move(usage),
                                                 });
}

AttemptFailure gateway_failure(std::string model, GatewayKind kind, std::string message) {
  return {
      .value =
          GatewayError{
              .task = std::string(TASK),
              .model = std::move(model),
              .kind = kind,
              .message = std::move(message),
          },
  };
}

using Polled = std::optional<std::expected<DeltaChunk, llm::LlmError>>;

// One model asked for a stream, up to its first text.
struct Candidate {
  std::string model;
  // The first text, none when the model gave none.
  std::optional<std::string> first;
  Evidence evidence;
  // Why there is no text; none for a stream that ended well without any.
  std::optional<AttemptFailure> failure;
  std::optional<DeltaStream> stream;
  // One limit covers the opening, the first text and the rest.
  Clock::time_point deadline;
};

asio::awaitable<Candidate> open_candidate(AppState state, ChatRequest req, std::string model) {
  Candidate out;
  out.model = model;
  out.deadline = Clock::now() + pipeline::FILTER_TIMEOUT;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto opened = co_await timeout<std::expected<DeltaStream, llm::LlmError>>(
      pipeline::FILTER_TIMEOUT, state.openrouter->execute_stream_as(std::move(req), model));
  if (!opened) {
    log::warn(kTarget, std::format("compose endpoint: stream open timeout; next model={}", model));
    out.failure = gateway_failure(
        model, GatewayKind::OpenTimeout,
        std::format("compose stream open timeout after {}s", pipeline::FILTER_TIMEOUT.count()));
    co_return out;
  }
  if (!*opened) {
    log::warn(kTarget, std::format("compose endpoint: stream open failed; next model={} error={}",
                                   model, to_string(opened->error())));
    out.failure = AttemptFailure::from_llm_error(TASK, model, opened->error());
    co_return out;
  }
  out.stream.emplace(std::move(**opened));
  while (!out.first) {
    auto polled = co_await timeout<Polled>(out.deadline - Clock::now(), out.stream->next());
    if (!polled) {
      log::warn(kTarget,
                std::format("compose endpoint: timeout before first token; next model={}", model));
      out.failure = gateway_failure(
          model, GatewayKind::TotalTimeout,
          std::format("compose stream timeout after {}s", pipeline::FILTER_TIMEOUT.count()));
      // The one end that drops what the stream had named by then.
      out.evidence = {};
      co_return out;
    }
    Polled& item = *polled;
    if (!item) {
      log::warn(
          kTarget,
          std::format("compose endpoint: stream ended with no content; next model={}", model));
      co_return out;
    }
    if (!*item) {
      log::warn(kTarget,
                std::format("compose endpoint: stream died before first token; next model={} "
                            "error={}",
                            model, to_string(item->error())));
      out.failure = AttemptFailure::from_llm_error(TASK, model, item->error());
      co_return out;
    }
    out.evidence.take(**item);
    if ((*item)->content && !(*item)->content->empty()) {
      out.first = std::move((*item)->content);
    }
  }
  co_return out;
}

// A composer under way: a model has given its first text.
struct Streaming {
  Compose compose;
  Candidate candidate;
  // How many models were asked, and what the ones before this failed of.
  std::int16_t attempts = 0;
  std::vector<AttemptFailure> failures;
};

// `ComposeFrame`.
std::string delta_frame(std::string_view content) {
  StructWriter w;
  w.begin_object().field("type").value("delta").field("content").value(content).end_object();
  return std::move(w).text();
}

std::string done_frame(const ComposeResponse& response) {
  StructWriter w;
  w.begin_object().field("type").value("done");
  write_fields(w, response);
  w.end_object();
  return std::move(w).text();
}

std::string error_frame(const AttemptFailure& failure, std::string_view message) {
  StructWriter w;
  w.begin_object()
      .field("type")
      .value("error")
      .field("code")
      .value(as_str(pipeline::stream_error_code_for(failure)))
      .field("retryable")
      .value(llm::failure::is_retryable_status(llm::failure::response_status_for(failure)))
      .field("message")
      .value(message)
      .field("user_message")
      .value("服务出现问题，请稍后再试")
      .end_object();
  return std::move(w).text();
}

// Why a stream that had begun gave no whole answer: the failure, and the `error` frame's message.
struct Death {
  AttemptFailure failure;
  std::string message;
};

// The stream's frames: the first text, the rest as it arrives, and `done`, or `error`. The audit
// row is written before the last frame.
asio::awaitable<void> drive(std::shared_ptr<Streaming> streaming, http::SseSink sink) {
  const std::string source = "compose_endpoint_stream";
  Streaming& self = *streaming;
  const Compose& compose = self.compose;
  const std::string& attempted = self.candidate.model;
  Evidence evidence = std::move(self.candidate.evidence);
  // Only a candidate with a first text, and so with a stream, is driven.
  // NOLINTBEGIN(bugprone-unchecked-optional-access)
  std::string text = std::move(*self.candidate.first);
  DeltaStream& stream = *self.candidate.stream;
  // NOLINTEND(bugprone-unchecked-optional-access)
  sink.send(delta_frame(text));
  std::optional<Death> died;
  while (!died) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    auto polled = co_await timeout<Polled>(self.candidate.deadline - Clock::now(), stream.next());
    if (!polled) {
      log::warn(kTarget, "compose endpoint: total timeout while streaming");
      died = Death{
          .failure =
              gateway_failure(attempted, GatewayKind::TotalTimeout, "composer stream timed out"),
          .message = "composer stream timed out",
      };
      break;
    }
    Polled& item = *polled;
    if (!item) {
      break;
    }
    if (!*item) {
      const std::string error = to_string(item->error());
      log::warn(kTarget, std::format("compose endpoint: stream died mid-flight error={}", error));
      died = Death{
          .failure = AttemptFailure::from_llm_error(TASK, evidence.served_model.value_or(attempted),
                                                    item->error()),
          .message = "composer stream failed: " + error,
      };
      break;
    }
    evidence.take(**item);
    if (const auto& content = (*item)->content; content && !content->empty()) {
      text += *content;
      sink.send(delta_frame(*content));
    }
  }

  // Whatever the end, the call may have been paid for.
  const std::optional<std::string> generation_id =
      co_await record_evidence(compose.state, evidence);
  if (died) {
    self.failures.push_back(died->failure);
    ImageComposeEventInsert event =
        compose.event(source, "exhausted", self.attempts, self.failures);
    event.generation_id = generation_id;
    event.last_failure = pipeline::operation_failure_pointer(self.failures);
    co_await pipeline::record_compose_event(compose.state.pool, std::move(event));
    sink.send(error_frame(died->failure, died->message));
    co_return;
  }
  pipeline::ComposeReply reply = pipeline::parse_compose_reply(core::trim(text));
  if (reply.prompt.empty()) {
    ImageComposeEventInsert event =
        compose.event(source, "exhausted", self.attempts, self.failures);
    event.generation_id = generation_id;
    event.last_failure = core::trim(text).empty() ? "empty" : "empty_prompt";
    co_await pipeline::record_compose_event(compose.state.pool, std::move(event));
    const std::string message = "composer returned no usable prompt";
    sink.send(error_frame(
        gateway_failure(evidence.served_model.value_or(attempted), GatewayKind::Decode, message),
        message));
    co_return;
  }
  const ComposeResponse response{
      .composed_prompt =
          pipeline::compose_image_prompt(compose.slots.style, compose.persona, reply.prompt),
      .subject = std::move(reply.prompt),
      .caption = std::move(reply.caption),
      .model = evidence.served_model.value_or(attempted),
      .generation_id = generation_id,
  };
  ImageComposeEventInsert event = compose.event(source, "ok", self.attempts, self.failures);
  event.subject = response.subject;
  event.caption = response.caption;
  event.composed_prompt = response.composed_prompt;
  event.generation_id = response.generation_id;
  co_await pipeline::record_compose_event(compose.state.pool, std::move(event));
  sink.send(done_frame(response));
}

// `compose_stream`: the chain is walked before there is a response, until a model has given its
// first text, so that a chain without one is an ordinary error with a status. What ends a model
// before that differs from `run_image_prompt_compose`: a stream that broke after it had named its
// generation is still in the row.
asio::awaitable<http::Response> answer_streamed(Compose compose) {
  ChatRequest req;
  req.model = compose.resolved.model;
  req.messages = {
      {.role = "system", .content = compose.resolved.compose_prompt},
      {.role = "user", .content = pipeline::render_compose_payload(compose.persona, compose.slots)},
  };
  req.temperature = static_cast<float>(compose.resolved.temperature);
  req.max_tokens = compose.resolved.max_tokens;
  req.sampling = compose.resolved.sampling;
  req.task = std::string(TASK);
  std::vector<std::string> chain{compose.resolved.model};
  chain.insert(chain.end(), compose.resolved.fallback_model.begin(),
               compose.resolved.fallback_model.end());

  std::int16_t attempts = 0;
  std::vector<AttemptFailure> failures;
  std::string last_failure = "gateway_error";
  // Of the last model asked.
  Evidence last;
  for (const std::string& model : chain) {
    // The model before this one answered, and was paid for: no other row will name it.
    if (last.generation_id) {
      // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
      // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
      co_await record_evidence(compose.state, std::move(last));
    }
    ++attempts;
    Candidate candidate = co_await open_candidate(compose.state, req, model);
    if (candidate.first) {
      const auto executor = co_await asio::this_coro::executor;
      co_return http::sse_response(
          executor, [streaming = std::make_shared<Streaming>(Streaming{
                         .compose = std::move(compose),
                         .candidate = std::move(candidate),
                         .attempts = attempts,
                         .failures = std::move(failures),
                     })](http::SseSink sink) { return drive(streaming, std::move(sink)); });
    }
    last = std::move(candidate.evidence);
    if (candidate.failure) {
      failures.push_back(std::move(*candidate.failure));
      last_failure = pipeline::operation_failure_pointer(failures);
    } else {
      last_failure = "empty";
    }
    // A stream that named anything, or ended well, was answered by someone.
    if (!last.served_model && (last.any() || !candidate.failure)) {
      last.served_model = model;
    }
  }

  const std::optional<std::string> generation_id =
      co_await record_evidence(compose.state, std::move(last));
  ImageComposeEventInsert event =
      compose.event("compose_endpoint_stream", "exhausted", attempts, failures);
  event.generation_id = generation_id;
  event.last_failure = last_failure;
  co_await pipeline::record_compose_event(compose.state.pool, std::move(event));
  co_return into_response(compose_chain_exhausted(failures, last_failure, TASK));
}

asio::awaitable<http::Response> compose_image(AppState state, http::Request request) {
  const auto instance_id = http::path_uuid(request, "instance_id");
  if (!instance_id) {
    co_return http::rejection_response(instance_id.error());
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto body = co_await http::json_body(request);
  if (!body) {
    co_return http::rejection_response(body.error());
  }
  auto req = http::decode_json(*body, read_compose_request);
  if (!req) {
    co_return http::rejection_response(req.error());
  }
  const bool stream = req->stream;
  // The authenticated tree has the request's user.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  const core::Uuid user_id = request.user.value();
  auto compose =
      co_await checked(std::move(state), request.head, *instance_id, user_id, std::move(*req));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!compose) {
    co_return into_response(compose.error());
  }
  if (stream) {
    co_return co_await answer_streamed(std::move(*compose));
  }
  co_return co_await answer_whole(std::move(*compose));
}

} // namespace

AppError compose_chain_exhausted(std::span<const AttemptFailure> failures,
                                 const std::optional<std::string>& last_failure,
                                 std::string_view task) {
  if (!failures.empty()) {
    return AppError::upstream(failures.back());
  }
  return AppError::upstream({
      .value =
          GatewayError{
              .task = std::string(task),
              .kind = GatewayKind::ChainExhausted,
              .message = std::format("image composer chain exhausted: {}",
                                     last_failure.value_or("no attempts")),
          },
  });
}

void persona(http::Router& router, const AppState& state) {
  router.add(
      boost::beast::http::verb::post, "/persona/{instance_id}/image/compose",
      [state](http::Request request) { return compose_image(state, std::move(request)); },
      authenticated(state));
}

} // namespace eros::server::routes
