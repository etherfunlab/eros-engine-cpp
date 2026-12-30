// SPDX-License-Identifier: MIT
#include "routes/voice.hpp"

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
#include "log.hpp"
#include "pipeline/dreaming.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/voice.hpp"
#include "routes/companion_stream.hpp"
#include "routes/router.hpp"
#include "task.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/text.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/beast/http/verb.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
namespace chat = store::repo::chat;
using core::json::JsonReader;
using core::json::StructWriter;
using pipeline::ProtocolFrame;

struct VoiceTurnRequest {
  std::string content;
  std::string client_msg_id;
  std::optional<AffinityScopeDto> affinity_scope;
  std::optional<core::MemoryScope> memory_scope;
};

struct VoiceInterruptRequest {
  // The message whose reply is being spoken.
  std::string client_msg_id;
  // What was played of it, nothing perhaps.
  std::string spoken_text;
};

VoiceTurnRequest read_turn_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 4> kFields{"content", "client_msg_id",
                                                           "affinity_scope", "memory_scope"};
  static constexpr std::array kDefaults{false, false, true, true};
  std::optional<std::string> content;
  std::optional<std::string> client_msg_id;
  std::optional<AffinityScopeDto> affinity_scope;
  std::optional<core::MemoryScope> memory_scope;
  dto::read_struct(reader, "struct VoiceTurnRequest", kFields, kDefaults, false,
                   [&](std::size_t i) {
                     switch (i) {
                     case 0:
                       content = reader.read_string();
                       break;
                     case 1:
                       client_msg_id = reader.read_string();
                       break;
                     case 2:
                       affinity_scope = dto::optional(reader, read_affinity_scope);
                       break;
                     default:
                       memory_scope = read_optional_memory_scope(reader);
                       break;
                     }
                   });
  if (!content) {
    reader.missing_field("content");
  }
  if (!client_msg_id) {
    reader.missing_field("client_msg_id");
  }
  return {
      .content = std::move(*content),
      .client_msg_id = std::move(*client_msg_id),
      .affinity_scope = std::move(affinity_scope),
      .memory_scope = memory_scope,
  };
}

VoiceInterruptRequest read_interrupt_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 2> kFields{"client_msg_id", "spoken_text"};
  static constexpr std::array kDefaults{false, false};
  std::optional<std::string> client_msg_id;
  std::optional<std::string> spoken_text;
  dto::read_struct(
      reader, "struct VoiceInterruptRequest", kFields, kDefaults, false,
      [&](std::size_t i) { (i == 0 ? client_msg_id : spoken_text) = reader.read_string(); });
  if (!client_msg_id) {
    reader.missing_field("client_msg_id");
  }
  if (!spoken_text) {
    reader.missing_field("spoken_text");
  }
  return {.client_msg_id = std::move(*client_msg_id), .spoken_text = std::move(*spoken_text)};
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

AppError duplicate() {
  return pre(409, "duplicate", "duplicate client_msg_id for this session", "这条消息已在处理");
}

std::expected<void, AppError> validate_client_msg_id(std::string_view id) {
  if (id.size() < MIN_CLIENT_MSG_ID_LEN || id.size() > MAX_CLIENT_MSG_ID_LEN ||
      !std::ranges::all_of(id, [](char c) { return c > ' ' && c < 0x7F; })) {
    return std::unexpected(pre(400, "invalid_payload", "client_msg_id invalid", "请求无效"));
  }
  return {};
}

std::expected<void, AppError> validate(const VoiceTurnRequest& req) {
  if (req.content.empty()) {
    return std::unexpected(
        pre(422, "unprocessable", "content must not be empty", "请输入一条消息"));
  }
  if (core::char_count(req.content) > MAX_CONTENT_CHARS) {
    return std::unexpected(pre(422, "unprocessable", "content too long", "消息过长，请缩短后重试"));
  }
  return validate_client_msg_id(req.client_msg_id);
}

std::expected<void, AppError> validate(const VoiceInterruptRequest& req) {
  if (core::char_count(req.spoken_text) > MAX_CONTENT_CHARS) {
    return std::unexpected(pre(422, "unprocessable", "spoken_text too long", "请求无效"));
  }
  return validate_client_msg_id(req.client_msg_id);
}

// The user's own voice session.
asio::awaitable<std::expected<chat::ChatSession, AppError>>
resolve_voice_session(store::Pool pool, core::Uuid session_id, core::Uuid user_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto found = co_await chat::get_session(pool, session_id);
  if (!found) {
    co_return std::unexpected(AppError::sqlx(found.error()));
  }
  if (!*found) {
    co_return std::unexpected(pre(404, "session_not_found", "session not found", "会话不存在"));
  }
  if ((*found)->user_id != user_id) {
    co_return std::unexpected(
        pre(403, "session_forbidden", "session not owned by JWT user", "无权访问该会话"));
  }
  // A row this route writes is a voice row, which must not come into another kind of session.
  if ((*found)->channel != "voice") {
    co_return std::unexpected(
        pre(409, "wrong_channel", "session is not a voice-channel session", "该会话不是语音会话"));
  }
  co_return std::move(**found);
}

// Counts the turn towards the relationship's scan, which only a text turn starts.
asio::awaitable<void> count_turn(store::Pool pool, core::Uuid instance_id,
                                 core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await pipeline::dreaming::bump_relationship(pool, instance_id, user_message_id, std::nullopt);
}

// `metadata` of the user's row: the scopes the request named, as it named them.
std::optional<core::Value> raw_scopes(const VoiceTurnRequest& req) {
  if (!req.memory_scope && !req.affinity_scope) {
    return std::nullopt;
  }
  core::Value out = core::Value::object();
  if (req.memory_scope) {
    out["memory_scope_raw"] = core::Value(core::Json(*req.memory_scope));
  }
  if (req.affinity_scope) {
    out["affinity_scope_raw"] = to_value(*req.affinity_scope);
  }
  return out;
}

struct StoredTurn {
  core::Uuid user_message_id;
  std::string content;
};

// The row the turn answers. A message sent again is answered again only when nothing came of it:
// neither a reply nor an interruption, as when its client lost the connection or no model answered.
// Then it is the stored text that is answered.
asio::awaitable<std::expected<StoredTurn, AppError>>
store_turn(AppState state, core::Uuid session_id, core::Uuid instance_id, VoiceTurnRequest req) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto stored = co_await chat::insert_voice_user_message(state.pool, session_id, req.content,
                                                               req.client_msg_id, raw_scopes(req));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!stored) {
    co_return std::unexpected(AppError::sqlx(stored.error()));
  }
  if (const auto* inserted = std::get_if<chat::VoiceUserInsert::Inserted>(&stored->value)) {
    if (!state.config->dreaming_voice_disabled) {
      spawn(co_await asio::this_coro::executor,
            count_turn(state.pool, instance_id, inserted->message_id));
    }
    co_return StoredTurn{.user_message_id = inserted->message_id,
                         .content = std::move(req.content)};
  }
  const core::Uuid id = std::get<chat::VoiceUserInsert::Duplicate>(stored->value).message_id;
  auto earlier = co_await chat::voice_turn_repair_state(state.pool, id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!earlier) {
    co_return std::unexpected(AppError::sqlx(earlier.error()));
  }
  // None when the id is that of a text message, which the session can hold.
  if (!*earlier || (*earlier)->has_reply || (*earlier)->interrupted) {
    co_return std::unexpected(duplicate());
  }
  if ((*earlier)->content != req.content) {
    // Without the texts, which the log must not hold.
    log::warn(log::kTarget,
              std::format("voice: repair retry carried different content; using the persisted turn "
                          "session_id={}",
                          session_id.to_string()));
  }
  co_return StoredTurn{.user_message_id = id, .content = std::move((*earlier)->content)};
}

// What the stream needs once the turn is accepted. The slot is held until the reply is done, or its
// client has gone.
struct Accepted {
  AppState state;
  StreamSlotGuard slot;
  pipeline::VoiceTurn turn;
  llm::model_config::ResolvedVoice resolved;
};

asio::awaitable<std::expected<Accepted, AppError>>
accept(AppState state, core::Uuid session_id, core::Uuid user_id, VoiceTurnRequest req) {
  if (auto valid = validate(req); !valid) {
    co_return std::unexpected(std::move(valid.error()));
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto session = co_await resolve_voice_session(state.pool, session_id, user_id);
  if (!session) {
    co_return std::unexpected(std::move(session.error()));
  }
  if (!session->instance_id) {
    co_return std::unexpected(
        pre(500, "internal", "session has no instance_id", "服务出现问题，请稍后再试"));
  }
  const core::Uuid instance_id = *session->instance_id;
  auto resolved = state.model_config->resolve_voice();
  if (!resolved) {
    co_return std::unexpected(pre(
        501, "voice_disabled", "voice is not configured on this deployment", "该服务未启用语音"));
  }
  const auto instance = co_await byoc::load_instance(state, instance_id);
  if (!instance) {
    co_return std::unexpected(instance.error());
  }
  if (!*instance) {
    co_return std::unexpected(AppError::not_found("instance not found"));
  }
  if ((*instance)->byoc() != nullptr) {
    co_return std::unexpected(byoc::unsupported("voice turns"));
  }
  auto slot = state.stream_slots->try_acquire(user_id, CONCURRENT_STREAMS_PER_USER);
  if (!slot) {
    co_return std::unexpected(
        pre(429, "rate_limited", "per-user stream cap reached", "请求过多，请稍后再试"));
  }
  const core::AffinityScope affinity_scope =
      req.affinity_scope ? req.affinity_scope->resolve() : core::AffinityScope{};
  const core::MemoryScope memory_scope = req.memory_scope.value_or(core::MemoryScope_default());
  auto stored = co_await store_turn(state, session_id, instance_id, std::move(req));
  if (!stored) {
    co_return std::unexpected(std::move(stored.error()));
  }
  co_return Accepted{
      .state = std::move(state),
      .slot = std::move(*slot),
      .turn =
          {
              .session_id = session_id,
              .instance_id = instance_id,
              .user_id = user_id,
              .user_message_id = stored->user_message_id,
              .content = std::move(stored->content),
              .affinity_scope = affinity_scope,
              .memory_scope = memory_scope,
              .session_metadata = std::move(session->metadata),
          },
      .resolved = std::move(*resolved),
  };
}

asio::awaitable<http::Response> voice_turn_stream(AppState state, http::Request request) {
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
  auto req = http::decode_json(*body, read_turn_request);
  if (!req) {
    co_return http::rejection_response(req.error());
  }
  // The authenticated tree has the request's user.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  const core::Uuid user_id = request.user.value();
  auto accepted = co_await accept(std::move(state), *session_id, user_id, std::move(*req));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!accepted) {
    co_return into_response(accepted.error());
  }
  const auto executor = co_await asio::this_coro::executor;
  co_return http::sse_response(
      executor,
      [accepted = std::make_shared<const Accepted>(std::move(*accepted))](
          http::SseSink sink) -> asio::awaitable<void> {
        co_await pipeline::run_voice_turn(
            accepted->state, accepted->turn, accepted->resolved,
            [&sink](const ProtocolFrame& frame) { sink.send(to_json_text(frame)); });
      });
}

// Stores what the user heard of the reply. Stopping the model is not its business: that is what a
// client does by leaving the stream. It asks no model, so it works without `[tasks.chat_voice]`.
asio::awaitable<std::expected<std::optional<core::Uuid>, AppError>>
interrupt(store::Pool pool, core::Uuid session_id, core::Uuid user_id, VoiceInterruptRequest req) {
  if (auto valid = validate(req); !valid) {
    co_return std::unexpected(std::move(valid.error()));
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto session = co_await resolve_voice_session(pool, session_id, user_id);
  if (!session) {
    co_return std::unexpected(std::move(session.error()));
  }
  const auto turn =
      co_await chat::resolve_latest_voice_user_turn(pool, session_id, std::move(req.client_msg_id));
  if (!turn) {
    co_return std::unexpected(AppError::sqlx(turn.error()));
  }
  if (std::holds_alternative<chat::LatestTurnLookup::NotFound>(turn->value)) {
    co_return std::unexpected(
        pre(404, "turn_not_found", "no such client_msg_id in this session", "该消息不存在"));
  }
  const auto* latest = std::get_if<chat::LatestTurnLookup::Latest>(&turn->value);
  if (latest == nullptr) {
    // Else a client could write over any reply she ever gave.
    co_return std::unexpected(pre(409, "not_latest_turn",
                                  "only the session's latest turn can be interrupted",
                                  "该回合已结束"));
  }
  // A turn that comes in between makes this one the last but one. It is still the one meant.
  const auto written = co_await chat::upsert_voice_interrupt(
      pool, session_id, latest->message_id, pipeline::new_ulid(), std::move(req.spoken_text));
  if (!written) {
    co_return std::unexpected(AppError::sqlx(written.error()));
  }
  co_return *written;
}

asio::awaitable<http::Response> voice_turn_interrupt(AppState state, http::Request request) {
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
  auto req = http::decode_json(*body, read_interrupt_request);
  if (!req) {
    co_return http::rejection_response(req.error());
  }
  // The authenticated tree has the request's user.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  const core::Uuid user_id = request.user.value();
  const auto reply = co_await interrupt(state.pool, *session_id, user_id, std::move(*req));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!reply) {
    co_return into_response(reply.error());
  }
  std::optional<std::string> message_id;
  if (*reply) {
    message_id = pipeline::ulid_string(**reply);
  }
  StructWriter w;
  w.begin_object().field("message_id").value(message_id).end_object();
  co_return http::json_response(200, std::move(w).text());
}

} // namespace

void voice(http::Router& router, const AppState& state) {
  router.add(
      boost::beast::http::verb::post, "/comp/voice/{session_id}/turn/stream",
      [state](http::Request request) { return voice_turn_stream(state, std::move(request)); },
      authenticated(state));
  router.add(
      boost::beast::http::verb::post, "/comp/voice/{session_id}/turn/interrupt",
      [state](http::Request request) { return voice_turn_interrupt(state, std::move(request)); },
      authenticated(state));
}

} // namespace eros::server::routes
