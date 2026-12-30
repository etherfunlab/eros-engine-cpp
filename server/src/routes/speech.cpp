// SPDX-License-Identifier: MIT
#include "routes/speech.hpp"

#include "app_state.hpp"
#include "byoc.hpp"
#include "cancelled.hpp"
#include "dto.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/rejection.hpp"
#include "http/response.hpp"
#include "http/router.hpp"
#include "http/sse.hpp"
#include "pipeline/activity.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/speech.hpp"
#include "routes/companion_stream.hpp"
#include "routes/router.hpp"

#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/beast/http/verb.hpp>

#include <array>
#include <cstddef>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
using core::json::JsonReader;
using core::json::StructWriter;
using pipeline::ProtocolFrame;

// How many messages one request may name.
constexpr std::size_t MAX_MESSAGES = 8;

struct SpeechRequest {
  std::vector<core::Uuid> message_ids;
  // Whether the model may rephrase her line.
  bool rewrite = false;
  bool stream = false;
};

SpeechRequest read_speech_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 3> kFields{"message_ids", "rewrite", "stream"};
  static constexpr std::array kDefaults{false, true, true};
  SpeechRequest out;
  bool named = false;
  dto::read_struct(reader, "struct SpeechRequest", kFields, kDefaults, false, [&](std::size_t i) {
    switch (i) {
    case 0:
      named = true;
      reader.begin_array("a sequence");
      while (reader.next_element()) {
        out.message_ids.push_back(core::json::read_uuid(reader));
      }
      break;
    case 1:
      out.rewrite = reader.read_bool();
      break;
    default:
      out.stream = reader.read_bool();
      break;
    }
  });
  if (!named) {
    reader.missing_field("message_ids");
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

bool acceptable(const std::vector<core::Uuid>& ids) {
  return !ids.empty() && ids.size() <= MAX_MESSAGES &&
         std::set<core::Uuid>(ids.begin(), ids.end()).size() == ids.size();
}

// What a request needs once its checks are passed. The slot is held until the items are done, or
// their client has gone.
struct Turn {
  AppState state;
  StreamSlotGuard slot;
  pipeline::SpeechJob job;
  llm::model_config::ResolvedSpeech resolved;
};

asio::awaitable<std::expected<Turn, AppError>> checked(AppState state, core::Uuid session_id,
                                                       core::Uuid user_id, SpeechRequest req) {
  if (!acceptable(req.message_ids)) {
    co_return std::unexpected(
        pre(422, "unprocessable", "message_ids must name 1 to 8 distinct messages", "请求无效"));
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto session = co_await resolve_send_session(state, session_id, user_id);
  if (!session) {
    co_return std::unexpected(session.error());
  }
  auto resolved = state.model_config->resolve_speech();
  if (!resolved) {
    co_return std::unexpected(pre(501, "speech_disabled",
                                  "speech markup is not configured on this deployment",
                                  "该服务未启用语音朗读"));
  }
  const auto instance = co_await byoc::load_instance(state, session->instance_id);
  if (!instance) {
    co_return std::unexpected(instance.error());
  }
  if (!*instance) {
    co_return std::unexpected(AppError::not_found("instance not found"));
  }
  if ((*instance)->byoc() != nullptr) {
    co_return std::unexpected(byoc::unsupported("speech markup"));
  }
  auto slot = state.stream_slots->try_acquire(user_id, CONCURRENT_STREAMS_PER_USER);
  if (!slot) {
    co_return std::unexpected(
        pre(429, "rate_limited", "per-user stream cap reached", "请求过多，请稍后再试"));
  }
  const auto turn = co_await pipeline::activity::turn_session(state.pool, session_id);
  if (!turn) {
    co_return std::unexpected(AppError::sqlx(turn.error()));
  }
  co_return Turn{
      .state = std::move(state),
      .slot = std::move(*slot),
      .job =
          {
              .session_id = session_id,
              .relationship = turn->relationship,
              .instance_id = session->instance_id,
              .message_ids = std::move(req.message_ids),
              .rewrite = req.rewrite,
          },
      .resolved = std::move(*resolved),
  };
}

// `SpeechItem`, untagged.
void write(StructWriter& w, const ProtocolFrame::SpeechDone& item) {
  w.begin_object()
      .field("message_id")
      .value(item.message_id)
      .field("text")
      .value(item.text)
      .field("truncated")
      .value(item.truncated)
      .field("model")
      .value(item.model)
      .field("usage")
      .value(item.usage)
      .field("generation_id")
      .value(item.generation_id)
      .end_object();
}

void write(StructWriter& w, const ProtocolFrame::ItemError& item) {
  w.begin_object()
      .field("message_id")
      .value(item.message_id)
      .field("error")
      .begin_object()
      .field("code")
      .value(item.code)
      .field("message")
      .value(item.message)
      .end_object()
      .end_object();
}

// The last frame of each message, by its id, and what ended the whole request.
struct Collected {
  std::map<std::string, std::variant<ProtocolFrame::SpeechDone, ProtocolFrame::ItemError>> items;
  std::optional<std::string> error;

  void take(ProtocolFrame frame) {
    if (auto* done = std::get_if<ProtocolFrame::SpeechDone>(&frame.value)) {
      const std::string id = done->message_id;
      items.emplace(id, std::move(*done));
    } else if (auto* failed = std::get_if<ProtocolFrame::ItemError>(&frame.value)) {
      const std::string id = failed->message_id;
      items.emplace(id, std::move(*failed));
    } else if (auto* ended = std::get_if<ProtocolFrame::Error>(&frame.value)) {
      error = std::move(ended->message);
    }
  }
};

// `SpeechResponse`: one item for each message, in the order of the request.
asio::awaitable<http::Response> answer_whole(Turn turn) {
  Collected got;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await pipeline::run_speech(turn.state, turn.job, turn.resolved,
                                [&got](ProtocolFrame frame) { got.take(std::move(frame)); });
  if (got.error) {
    co_return into_response(AppError::internal(std::move(*got.error)));
  }
  StructWriter w;
  w.begin_object().field("items").begin_array();
  for (const core::Uuid& id : turn.job.message_ids) {
    if (const auto item = got.items.find(id.to_string()); item != got.items.end()) {
      std::visit([&w](const auto& found) { write(w, found); }, item->second);
    }
  }
  w.end_array().end_object();
  co_return http::json_response(200, std::move(w).text());
}

asio::awaitable<http::Response> speech_markup(AppState state, http::Request request) {
  const auto session_id = http::path_uuid(request, "session_id");
  if (!session_id) {
    co_return http::rejection_response(session_id.error());
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto body = co_await http::json_body(request);
  if (!body) {
    co_return http::rejection_response(body.error());
  }
  auto req = http::decode_json(*body, read_speech_request);
  if (!req) {
    co_return http::rejection_response(req.error());
  }
  const bool stream = http::wants_stream(request.head, req->stream);
  // The authenticated tree has the request's user.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  const core::Uuid user_id = request.user.value();
  auto turn = co_await checked(std::move(state), *session_id, user_id, std::move(*req));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!turn) {
    co_return into_response(turn.error());
  }
  if (!stream) {
    co_return co_await answer_whole(std::move(*turn));
  }
  const auto executor = co_await asio::this_coro::executor;
  co_return http::sse_response(executor,
                               [turn = std::make_shared<const Turn>(std::move(*turn))](
                                   http::SseSink sink) -> asio::awaitable<void> {
                                 co_await pipeline::run_speech(turn->state, turn->job,
                                                               turn->resolved,
                                                               [&sink](const ProtocolFrame& frame) {
                                                                 sink.send(to_json_text(frame));
                                                               });
                               });
}

} // namespace

void speech(http::Router& router, const AppState& state) {
  router.add(
      boost::beast::http::verb::post, "/comp/chat/{session_id}/messages/speech",
      [state](http::Request request) { return speech_markup(state, std::move(request)); },
      authenticated(state));
}

} // namespace eros::server::routes
