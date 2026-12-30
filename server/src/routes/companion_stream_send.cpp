// SPDX-License-Identifier: MIT
// `POST /comp/chat/{session_id}/message/stream`: the handler of upstream's
// `routes/companion_stream.rs`, and what it does with a request `companion_stream.cpp` has read.
#include "routes/companion_stream.hpp"

#include "app_state.hpp"
#include "byoc.hpp"
#include "byok.hpp"
#include "cancelled.hpp"
#include "config/env.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/rejection.hpp"
#include "http/response.hpp"
#include "http/router.hpp"
#include "http/sse.hpp"
#include "log.hpp"
#include "pipeline/activity.hpp"
#include "pipeline/chat_queue.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/handlers.hpp"
#include "pipeline/stream.hpp"
#include "prompt/holiday.hpp"
#include "rng.hpp"
#include "routes/companion.hpp"
#include "routes/companion_async.hpp"
#include "routes/router.hpp"
#include "task.hpp"
#include "timeout.hpp"

#include "eros/core/effects.hpp"
#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/chat_queue.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/beast/http/verb.hpp>

#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
namespace chat = store::repo::chat;
using pipeline::ProtocolFrame;
using store::repo::chat_queue::ClaimedEnqueueOutcome;

AppError invalid_payload(std::string message) {
  return byok::pre_error(400, "invalid_payload", std::move(message));
}

std::optional<core::UserAction> action_of(const StreamSendRequest& req) {
  if (!req.action) {
    return std::nullopt;
  }
  auto action = req.action->to_core();
  return action ? std::optional(std::move(*action)) : std::nullopt;
}

std::optional<std::string> outfit_of(const StreamSendRequest& req) {
  return validated_outfit(req.outfit).value_or(std::nullopt);
}

// What the request's validation makes of it for the turn.
struct Validated {
  std::vector<core::PromptTrait> prompt_traits;
  std::optional<core::LlmAudit> audit;
  std::shared_ptr<const byok::ByokTurn> byok;
};

// Every check made before the database is asked anything.
std::expected<Validated, AppError> validated(const AppState& state,
                                             const boost::beast::http::request_header<>& head,
                                             const StreamSendRequest& req, core::Uuid user_id) {
  if (req.character) {
    if (auto key = byoc::admit(state.config->keys(config::Gate::Byoc), head); !key) {
      return std::unexpected(std::move(key.error()));
    }
  }
  if (auto valid = validate_payload(req); !valid) {
    return std::unexpected(std::move(valid.error()));
  }
  if (auto valid = validate_image_capability(req, *state.model_config); !valid) {
    return std::unexpected(std::move(valid.error()));
  }
  auto traits = validate_prompt_traits(req.prompt_traits.value_or(std::vector<PromptTraitDto>{}));
  if (!traits) {
    return std::unexpected(invalid_payload(to_string(traits.error())));
  }
  auto audit = validate_llm_audit(req.audit);
  if (!audit) {
    return std::unexpected(invalid_payload(to_string(audit.error())));
  }
  std::shared_ptr<const byok::ByokTurn> byok;
  if (req.byok) {
    auto prepared = byok::admit_and_prepare(state, head, *req.byok, user_id);
    if (!prepared) {
      return std::unexpected(std::move(prepared.error()));
    }
    byok = std::move(*prepared);
  }
  return Validated{
      .prompt_traits = std::move(*traits),
      .audit = std::move(*audit),
      .byok = std::move(byok),
  };
}

// `load_instance` and `into_persona`: the persona of a genome instance. Opening the card of a BYOC
// one is stage 5's, so such an instance is refused as a route that does not serve it refuses it.
asio::awaitable<std::expected<core::CompanionPersona, AppError>>
load_persona(store::Pool pool, core::Uuid instance_id, bool has_character) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto persona = co_await store::repo::persona::load_companion(pool, instance_id);
  if (!persona) {
    co_return std::unexpected(AppError::sqlx(persona.error()));
  }
  if (*persona) {
    if (has_character) {
      co_return std::unexpected(invalid_payload("character is only accepted for a BYOC instance"));
    }
    co_return std::move(**persona);
  }
  const auto byoc = co_await store::repo::persona::load_byoc_instance(pool, instance_id);
  if (!byoc) {
    co_return std::unexpected(AppError::sqlx(byoc.error()));
  }
  if (!*byoc) {
    co_return std::unexpected(AppError::not_found("instance not found"));
  }
  if (!has_character) {
    co_return std::unexpected(invalid_payload("character is required for a BYOC instance"));
  }
  co_return std::unexpected(byoc::unsupported("message/stream"));
}

// `resolve_quote`: the message the request answers, as the model reads it; none when the session
// has no such message.
asio::awaitable<std::expected<std::optional<core::QuotedMessage>, AppError>>
resolve_quote(store::Pool pool, core::Uuid session_id, std::optional<core::Uuid> reply_to) {
  if (!reply_to) {
    co_return std::nullopt;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto found = co_await chat::message_by_id_in_session(pool, session_id, *reply_to);
  if (!found) {
    co_return std::unexpected(AppError::sqlx(found.error()));
  }
  if (!*found) {
    co_return std::nullopt;
  }
  const chat::ChatMessage& row = **found;
  co_return core::QuotedMessage{
      .message_id = row.id,
      .role = row.role,
      .content = pipeline::handlers::model_facing_assistant_text(row, false),
      .sent_at = row.sent_at,
      .trigger = std::nullopt,
  };
}

// `build_user_row_metadata`: what the user row keeps of its request. The `_raw` keys are the
// request's own values, beside the resolved ones the assistant row records. None when there is
// nothing to keep.
std::optional<core::Value>
build_user_row_metadata(const StreamSendRequest& req,
                        const std::optional<core::QuotedMessage>& quote) {
  core::Value out = core::Value::object();
  if (req.tier) {
    out["tier"] = *req.tier;
  }
  if (req.image_url) {
    out["image_url"] = *req.image_url;
  }
  if (const auto action = action_of(req)) {
    out["action"] = core::stored_action(*action, req.action && req.action->fkk_set());
  }
  if (const auto outfit = outfit_of(req)) {
    out["outfit"] = *outfit;
  }
  if (req.memory_scope) {
    out["memory_scope_raw"] = core::Value(core::Json(*req.memory_scope));
  }
  if (req.affinity_scope) {
    out["affinity_scope_raw"] = to_value(*req.affinity_scope);
  }
  if (req.prompt_traits) {
    core::Value traits = core::Value::array();
    for (const PromptTraitDto& trait : *req.prompt_traits) {
      traits.push_back(to_value(trait));
    }
    out["prompt_traits_raw"] = std::move(traits);
  }
  holiday::record_raw(out, req.user_timezone, req.user_country, req.user_region);
  if (quote) {
    out["reply_to_message_id"] = quote->message_id.to_string();
  } else if (req.reply_to_message_id) {
    out["reply_to_error"] = "not_found";
  }
  return out.empty() ? std::nullopt : std::optional(std::move(out));
}

QueuedTurnParams queued_params(const StreamSendRequest& req) {
  std::optional<byok::QueuedByok> queued_byok;
  if (req.byok) {
    queued_byok = byok::QueuedByok{.fallback_to_platform = req.byok->fallback_to_platform};
  }
  return {
      .tier = req.tier,
      .memory_scope = req.memory_scope,
      .affinity_scope = req.affinity_scope,
      .prompt_traits = req.prompt_traits,
      .audit = req.audit,
      .image_url = req.image_url,
      .image = req.image,
      .reply_to_message_id = req.reply_to_message_id,
      .user_timezone = holiday::bounded_raw(req.user_timezone),
      .user_country = holiday::bounded_raw(req.user_country),
      .user_region = holiday::bounded_raw(req.user_region),
      .user_gender = read_user_gender(req.user_gender),
      .action = req.action,
      .outfit = outfit_of(req),
      .byok = queued_byok,
  };
}

AppError duplicate(std::string_view code, std::string message, std::string user_message,
                   core::Uuid user_message_id) {
  return AppError::stream_pre({
      .status = 409,
      .code = code,
      .message = std::move(message),
      .user_message = std::move(user_message),
      .original_user_message_id = user_message_id,
  });
}

// The turn, apart from the request that asked for it: a client that goes away does not end it. It
// holds the stream slot until its queue row is settled. When it throws, the stream ends after the
// frames sent, the slot is given back and the queue row stays `claimed`.
asio::awaitable<void> drive_turn(AppState state, StreamSlotGuard /*slot*/,
                                 pipeline::chat_queue::ClaimedTurn turn, pipeline::TurnInputs in,
                                 http::SseSink sink) {
  ThreadRng rng;
  const pipeline::FrameSink tap = [&sink](const ProtocolFrame& frame) {
    sink.send(to_json_text(frame));
  };
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto outcome = co_await timeout<pipeline::chat_queue::TurnOutcome>(
      state.config->chat_queue.generation_timeout,
      pipeline::chat_queue::drive_to_exhaustion(state, std::move(in), tap, &rng));
  if (!outcome) {
    tap(ProtocolFrame::Error{
        .code = pipeline::StreamErrorCode::GenerationTimeout,
        .retryable = true,
        .message = "generation timeout",
        .user_message = "生成超时，请稍后再试",
    });
    outcome = {.failure = "generation timeout"};
  }
  // The stream ends with the turn, not with the writes that settle it.
  sink.close();
  co_await pipeline::chat_queue::settle_turn(state, turn, std::move(*outcome));
}

// The turn's lingering effects as the live turn read them; none, after a warning, when they cannot
// be read.
asio::awaitable<std::vector<core::ActiveEffect>>
replayed_effects(store::Pool pool, core::Uuid session_id, core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto turn = co_await pipeline::activity::turn_session(pool, session_id);
  std::expected<std::vector<core::ActiveEffect>, store::Error> effects;
  if (turn) {
    effects = co_await pipeline::handlers::load_effects(pool, turn->relationship, user_message_id);
  } else {
    effects = std::unexpected(turn.error());
  }
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!effects) {
    log::warn(log::kTarget, std::format("replay: lingering effects read failed: {}",
                                        store::to_string(effects.error())));
    co_return std::vector<core::ActiveEffect>{};
  }
  co_return std::move(*effects);
}

// The needs the turn's reply was written with: what `metadata` of the user's row says, else the
// levels carried to it. None without the judge, and none when they cannot be read.
asio::awaitable<std::optional<core::Needs>> replayed_needs(AppState state, core::Uuid instance_id,
                                                           core::Uuid user_message_id,
                                                           std::optional<core::Value> metadata) {
  if (!state.model_config->pde_enabled()) {
    co_return std::nullopt;
  }
  if (metadata && metadata->contains("needs")) {
    try {
      co_return core::Json((*metadata)["needs"]).get<core::Needs>();
      // Malformed needs are none. NOLINTNEXTLINE(bugprone-empty-catch)
    } catch (const core::Json::exception&) {
    }
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto habits = co_await pipeline::handlers::load_habits(state.pool, instance_id);
  if (!habits) {
    co_return std::nullopt;
  }
  const auto needs = co_await pipeline::handlers::load_needs(
      state.pool, instance_id, user_message_id, core::utc_now(), *habits);
  co_return needs.value_or(std::nullopt);
}

// The stream of a turn already answered. The slot is the body's: it is free once the stream has
// been written, or its client is seen to be gone.
asio::awaitable<http::Response> replay(AppState state, StreamSlotGuard slot, core::Uuid session_id,
                                       core::Uuid instance_id,
                                       ClaimedEnqueueOutcome::Replay settled) {
  std::vector<ProtocolFrame> frames;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto row =
      co_await chat::message_by_id_in_session(state.pool, session_id, settled.user_message_id);
  std::optional<core::Value> metadata;
  if (row && *row) {
    metadata = (*row)->metadata;
  }
  if (metadata) {
    if (auto frame = pipeline::action_response_frame(settled.user_message_id, &*metadata)) {
      frames.push_back(std::move(*frame));
    }
  }
  const auto needs =
      co_await replayed_needs(state, instance_id, settled.user_message_id, std::move(metadata));
  const auto effects = co_await replayed_effects(state.pool, session_id, settled.user_message_id);
  if (auto frame = pipeline::body_state_frame(settled.user_message_id, effects, needs)) {
    frames.push_back(std::move(*frame));
  }
  const auto executor = co_await asio::this_coro::executor;
  auto [response, sink] = http::sse_response(executor);
  response.stream->held = std::make_shared<StreamSlotGuard>(std::move(slot));
  for (const ProtocolFrame& frame : frames) {
    sink.send(to_json_text(frame));
  }
  pipeline::replay_stream(state, settled.ghost, settled.assistant_chain,
                          [&sink](const ProtocolFrame& frame) { sink.send(to_json_text(frame)); });
  co_return std::move(response);
}

// The request after its checks.
asio::awaitable<std::expected<http::Response, AppError>> send(AppState state, core::Uuid session_id,
                                                              core::Uuid user_id,
                                                              StreamSendRequest req,
                                                              Validated valid) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto resolved = co_await resolve_send_session(state, session_id, user_id);
  if (!resolved) {
    co_return std::unexpected(std::move(resolved.error()));
  }
  const core::Uuid instance_id = resolved->instance_id;
  auto persona = co_await load_persona(state.pool, instance_id, req.character.has_value());
  if (!persona) {
    co_return std::unexpected(std::move(persona.error()));
  }
  const auto admitted = co_await pipeline::activity::admit_send(
      state, std::move(resolved->session), instance_id, req.client_msg_id, action_of(req), false,
      core::utc_now());
  if (!admitted) {
    co_return std::unexpected(admitted.error());
  }
  auto slot = state.stream_slots->try_acquire(user_id, CONCURRENT_STREAMS_PER_USER);
  if (!slot) {
    co_return std::unexpected(AppError::stream_pre({
        .status = 429,
        .code = "rate_limited",
        .message = std::format("per-user stream cap reached ({})", CONCURRENT_STREAMS_PER_USER),
        .user_message = "请求过多，请稍后再试",
        .original_user_message_id = std::nullopt,
    }));
  }
  auto quote = co_await resolve_quote(state.pool, session_id, req.reply_to_message_id);
  if (!quote) {
    co_return std::unexpected(std::move(quote.error()));
  }
  auto outcome = co_await store::repo::chat_queue::enqueue_user_message_claimed(
      state.pool, session_id, req.content, req.client_msg_id, "user",
      build_user_row_metadata(req, *quote), user_id, to_value(queued_params(req)));
  if (!outcome) {
    co_return std::unexpected(AppError::sqlx(outcome.error()));
  }
  if (const auto* busy = std::get_if<ClaimedEnqueueOutcome::DuplicateInProgress>(&outcome->value)) {
    co_return std::unexpected(duplicate("duplicate_in_progress",
                                        "same (session_id, client_msg_id) is still generating",
                                        "上一条消息正在处理中，请稍候", busy->user_message_id));
  }
  if (const auto* failed = std::get_if<ClaimedEnqueueOutcome::DuplicateFailed>(&outcome->value)) {
    co_return std::unexpected(duplicate(
        "duplicate_failed",
        "same (session_id, client_msg_id) terminally failed; a same-id retry can never succeed",
        "这条消息发送失败，请重新发送", failed->user_message_id));
  }
  if (auto* settled = std::get_if<ClaimedEnqueueOutcome::Replay>(&outcome->value)) {
    co_return co_await replay(state, std::move(*slot), session_id, instance_id,
                              std::move(*settled));
  }

  const auto& claimed = std::get<ClaimedEnqueueOutcome::Claimed>(outcome->value);
  const pipeline::chat_queue::ClaimedTurn turn{
      .queue_id = claimed.queue_id,
      .user_message_id = claimed.user_message_id,
  };
  pipeline::TurnInputs in{
      .message =
          {
              .user_message_id = claimed.user_message_id,
              .session_id = session_id,
              .user_id = user_id,
              .instance_id = instance_id,
              .content = std::move(req.content),
              .prompt_traits = std::move(valid.prompt_traits),
              .audit = std::move(valid.audit),
              .tier = std::move(req.tier),
              .memory_scope = req.memory_scope.value_or(core::MemoryScope_default()),
              .affinity_scope =
                  req.affinity_scope ? req.affinity_scope->resolve() : core::AffinityScope(),
              .quote = std::move(*quote),
              .action = action_of(req),
              .fkk = req.action && req.action->fkk_set(),
              .outfit = outfit_of(req),
              .image_url = std::move(req.image_url),
              .image = std::move(req.image),
              .user_locale = holiday::UserLocale::resolve(req.user_timezone, req.user_country,
                                                          req.user_region),
              .user_gender = read_user_gender(req.user_gender),
          },
      .persona = std::move(*persona),
      .byok = std::move(valid.byok),
  };
  const auto executor = co_await asio::this_coro::executor;
  auto [response, sink] = http::sse_response(executor);
  spawn(executor, drive_turn(state, std::move(*slot), turn, std::move(in), std::move(sink)));
  co_return std::move(response);
}

asio::awaitable<http::Response> send_message_stream(AppState state, http::Request request) {
  const auto session_id = http::path_uuid(request, "session_id");
  if (!session_id) {
    co_return http::rejection_response(session_id.error());
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto body = co_await http::json_body(request);
  if (!body) {
    co_return http::rejection_response(std::move(body.error()));
  }
  auto req = http::decode_json(*body, &read_stream_send_request);
  if (!req) {
    co_return http::rejection_response(std::move(req.error()));
  }
  // `require_auth` sets the user on every request of the authenticated tree, before the handler.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  const core::Uuid user_id = *request.user;
  auto valid = validated(state, request.head, *req, user_id);
  if (!valid) {
    co_return into_response(valid.error());
  }
  auto response = co_await send(state, *session_id, user_id, std::move(*req), std::move(*valid));
  if (!response) {
    co_return into_response(response.error());
  }
  co_return std::move(*response);
}

} // namespace

void companion_stream(http::Router& router, const AppState& state) {
  router.add(
      boost::beast::http::verb::post, "/comp/chat/{session_id}/message/stream",
      [state](http::Request request) { return send_message_stream(state, std::move(request)); },
      authenticated(state));
}

} // namespace eros::server::routes
