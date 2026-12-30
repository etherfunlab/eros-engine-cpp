// SPDX-License-Identifier: MIT
#include "routes/companion_async.hpp"

#include "app_state.hpp"
#include "byoc.hpp"
#include "byok.hpp"
#include "config/env.hpp"
#include "dto.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/rejection.hpp"
#include "http/response.hpp"
#include "http/router.hpp"
#include "pipeline/activity.hpp"
#include "pipeline/notify.hpp"
#include "prompt/holiday.hpp"
#include "routes/companion.hpp"
#include "routes/companion_stream.hpp"
#include "routes/router.hpp"
#include "routes/user_gender.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/chat_queue.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/beast/http/verb.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
using core::json::JsonReader;
using store::repo::chat_queue::EnqueueOutcome;

AppError invalid_payload(std::string message) {
  return byok::pre_error(400, "invalid_payload", std::move(message));
}

template <class T, class Write> core::Value or_null(const std::optional<T>& value, Write write) {
  return value ? write(*value) : core::Value(nullptr);
}

core::Value text(const std::string& s) { return s; }

// `Option<UserGender>`, a queue row's own word for it.
std::optional<UserGender> read_gender(JsonReader& reader) {
  static constexpr std::array<std::string_view, 2> kNames{"male", "female"};
  return dto::optional(reader, [](JsonReader& r) {
    return r.read_unit_variant(kNames) == 0 ? UserGender::Male : UserGender::Female;
  });
}

// Every check made before the database is asked anything. The worker drives the turn from its
// stored params, where no BYOK configuration and no card may be, so neither is taken.
std::expected<void, AppError> validated(const AppState& state, const StreamSendRequest& req) {
  if (req.byok) {
    return std::unexpected(invalid_payload("byok is not accepted on the async endpoint"));
  }
  if (req.character) {
    return std::unexpected(invalid_payload("character is not accepted on the async endpoint"));
  }
  if (auto valid = validate_payload(req); !valid) {
    return valid;
  }
  if (auto valid = validate_image_capability(req, *state.model_config); !valid) {
    return valid;
  }
  if (auto traits =
          validate_prompt_traits(req.prompt_traits.value_or(std::vector<PromptTraitDto>{}));
      !traits) {
    return std::unexpected(invalid_payload(to_string(traits.error())));
  }
  if (auto audit = validate_llm_audit(req.audit); !audit) {
    return std::unexpected(invalid_payload(to_string(audit.error())));
  }
  return {};
}

// `AsyncSendResponse`.
http::Response sent(unsigned http_status, std::string_view status, core::Uuid user_message_id) {
  core::json::StructWriter w;
  w.begin_object()
      .field("status")
      .value(status)
      .field("user_message_id")
      .value(user_message_id.to_string())
      .end_object();
  return http::json_response(http_status, std::move(w).text());
}

// The request after its checks.
asio::awaitable<std::expected<http::Response, AppError>>
send(AppState state, core::Uuid session_id, core::Uuid user_id, StreamSendRequest req) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto resolved = co_await resolve_send_session(state, session_id, user_id);
  if (!resolved) {
    co_return std::unexpected(std::move(resolved.error()));
  }
  const core::Uuid instance_id = resolved->instance_id;
  const auto instance = co_await server::byoc::load_instance(state, instance_id);
  if (!instance) {
    co_return std::unexpected(instance.error());
  }
  if (!*instance) {
    co_return std::unexpected(AppError::not_found("instance not found"));
  }
  if ((*instance)->byoc() != nullptr) {
    co_return std::unexpected(server::byoc::unsupported("the async send route"));
  }
  const auto admitted = co_await pipeline::activity::admit_send(
      state, std::move(resolved->session), instance_id, req.client_msg_id, action_of(req), false,
      core::utc_now());
  if (!admitted) {
    co_return std::unexpected(admitted.error());
  }
  const auto quote = co_await resolve_quote(state.pool, session_id, req.reply_to_message_id);
  if (!quote) {
    co_return std::unexpected(quote.error());
  }
  const std::int64_t pending_cap = state.config->chat_queue.pending_cap;
  const auto outcome = co_await store::repo::chat_queue::enqueue_user_message(
      state.pool, session_id, req.content, req.client_msg_id, "user",
      build_user_row_metadata(req, *quote), user_id, to_value(queued_params(req)), pending_cap);
  if (!outcome) {
    co_return std::unexpected(AppError::sqlx(outcome.error()));
  }
  if (const auto* queued = std::get_if<EnqueueOutcome::Queued>(&outcome->value)) {
    state.chat_queue_notify->notify_one();
    co_return sent(202, "queued", queued->user_message_id);
  }
  if (const auto* waiting = std::get_if<EnqueueOutcome::AlreadyQueued>(&outcome->value)) {
    co_return sent(202, "already_queued", waiting->user_message_id);
  }
  if (const auto* answered = std::get_if<EnqueueOutcome::AlreadyCompleted>(&outcome->value)) {
    co_return sent(200, "already_completed", answered->user_message_id);
  }
  if (const auto* failed = std::get_if<EnqueueOutcome::Failed>(&outcome->value)) {
    co_return sent(200, "failed", failed->user_message_id);
  }
  co_return std::unexpected(AppError::stream_pre({
      .status = 429,
      .code = "rate_limited",
      .message = std::format("per-session pending cap reached ({})", pending_cap),
      .user_message = "请求过多，请稍后再试",
      .original_user_message_id = std::nullopt,
  }));
}

asio::awaitable<http::Response> send_message_async(AppState state, http::Request request) {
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
  if (const auto valid = validated(state, *req); !valid) {
    co_return into_response(valid.error());
  }
  // `require_auth` sets the user on every request of the authenticated tree, before the handler.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  auto response = co_await send(state, *session_id, *request.user, std::move(*req));
  if (!response) {
    co_return into_response(response.error());
  }
  co_return std::move(*response);
}

} // namespace

core::Value to_value(const QueuedTurnParams& params) {
  core::Value out = core::Value::object();
  out["tier"] = or_null(params.tier, text);
  out["memory_scope"] = or_null(params.memory_scope, [](core::MemoryScope scope) {
    core::Json j;
    to_json(j, scope);
    return core::Value(j.get<std::string>());
  });
  out["affinity_scope"] =
      or_null(params.affinity_scope, [](const AffinityScopeDto& v) { return to_value(v); });
  out["prompt_traits"] =
      or_null(params.prompt_traits, [](const std::vector<PromptTraitDto>& traits) {
        core::Value list = core::Value::array();
        for (const PromptTraitDto& trait : traits) {
          list.push_back(to_value(trait));
        }
        return list;
      });
  out["audit"] = or_null(params.audit, [](const LlmAuditDto& v) { return to_value(v); });
  out["image_url"] = or_null(params.image_url, text);
  out["image"] = or_null(params.image, [](const ImageReplyParams& v) { return to_value(v); });
  out["reply_to_message_id"] = or_null(params.reply_to_message_id,
                                       [](const core::Uuid& id) { return text(id.to_string()); });
  out["user_timezone"] = or_null(params.user_timezone, text);
  out["user_country"] = or_null(params.user_country, text);
  out["user_region"] = or_null(params.user_region, text);
  if (params.user_gender) {
    out["user_gender"] = to_value(*params.user_gender);
  }
  out["action"] = or_null(params.action, [](const UserActionDto& v) { return to_value(v); });
  if (params.outfit) {
    out["outfit"] = *params.outfit;
  }
  if (params.byok) {
    out["byok"] = byok::to_value(*params.byok);
  }
  return out;
}

QueuedTurnParams read_queued_turn_params(JsonReader& reader) {
  static constexpr std::array<std::string_view, 15> kFields{
      "tier",          "memory_scope", "affinity_scope", "prompt_traits",
      "audit",         "image_url",    "image",          "reply_to_message_id",
      "user_timezone", "user_country", "user_region",    "user_gender",
      "action",        "outfit",       "byok",
  };
  static constexpr std::array kDefaults{
      true, true, true, true, true, true, true, true, true, true, true, true, true, true, true,
  };
  QueuedTurnParams out;
  dto::read_struct(reader, "struct QueuedTurnParams", kFields, kDefaults, false,
                   [&](std::size_t i) {
                     switch (i) {
                     case 0:
                       out.tier = dto::read_optional_string(reader);
                       break;
                     case 1:
                       out.memory_scope = read_optional_memory_scope(reader);
                       break;
                     case 2:
                       out.affinity_scope = dto::optional(reader, read_affinity_scope);
                       break;
                     case 3:
                       out.prompt_traits = dto::optional(reader, read_prompt_trait_dtos);
                       break;
                     case 4:
                       out.audit = dto::optional(reader, read_llm_audit_dto);
                       break;
                     case 5:
                       out.image_url = dto::read_optional_string(reader);
                       break;
                     case 6:
                       out.image = dto::optional(reader, read_image_params);
                       break;
                     case 7:
                       out.reply_to_message_id = dto::optional(reader, core::json::read_uuid);
                       break;
                     case 8:
                       out.user_timezone = dto::read_optional_string(reader);
                       break;
                     case 9:
                       out.user_country = dto::read_optional_string(reader);
                       break;
                     case 10:
                       out.user_region = dto::read_optional_string(reader);
                       break;
                     case 11:
                       out.user_gender = read_gender(reader);
                       break;
                     case 12:
                       out.action = dto::optional(reader, read_user_action);
                       break;
                     case 13:
                       out.outfit = dto::read_optional_string(reader);
                       break;
                     default:
                       out.byok = dto::optional(reader, byok::read_queued_byok);
                       break;
                     }
                   });
  return out;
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
      .outfit = validated_outfit(req.outfit).value_or(std::nullopt),
      .byok = queued_byok,
  };
}

void companion_async(http::Router& router, const AppState& state) {
  router.add(
      boost::beast::http::verb::post, "/v2/comp/session/{session_id}/message/async",
      [state](http::Request request) { return send_message_async(state, std::move(request)); },
      authenticated(state));
}

} // namespace eros::server::routes
