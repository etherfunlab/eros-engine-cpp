// SPDX-License-Identifier: MIT
#include "error.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_error.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/json_write.hpp"
#include "eros/llm/failure.hpp"
#include "eros/store/error.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace eros::server {

namespace {

struct Shape {
  unsigned status;
  std::string_view code;
  // thiserror's prefix of the variant's text.
  std::string_view prefix;
};

Shape shape_of(AppError::Kind kind) {
  using Kind = AppError::Kind;
  switch (kind) {
  case Kind::NotFound:
    return {.status = 404, .code = "not_found", .prefix = "not found: "};
  case Kind::Unauthorized:
    return {.status = 401, .code = "unauthorized", .prefix = "unauthorized: "};
  case Kind::BadRequest:
    return {.status = 400, .code = "bad_request", .prefix = "bad request: "};
  case Kind::Forbidden:
    return {.status = 403, .code = "forbidden", .prefix = "forbidden: "};
  case Kind::Conflict:
    return {.status = 409, .code = "conflict", .prefix = "conflict: "};
  case Kind::Unprocessable:
    return {.status = 422, .code = "unprocessable", .prefix = "unprocessable: "};
  case Kind::NotImplemented:
    return {.status = 501, .code = "not_implemented", .prefix = "not implemented: "};
  case Kind::TooManyRequests:
    return {.status = 429, .code = "too_many_requests", .prefix = "too many requests: "};
  case Kind::Upstream:
    return {.status = 502, .code = "upstream", .prefix = "upstream failure: "};
  case Kind::Internal:
    return {.status = 500, .code = "internal", .prefix = "internal: "};
  case Kind::Sqlx:
  case Kind::Json:
    return {.status = 500, .code = "internal", .prefix = ""};
  case Kind::StreamPre:
    break;
  }
  return {.status = 500, .code = "internal", .prefix = "stream pre-error: "};
}

http::Response upstream_response(const AppError& error, const llm::failure::AttemptFailure& f) {
  const std::uint16_t status = llm::failure::response_status_for(f);
  core::Value body = {
      {"error", shape_of(error.kind).code},
      {"message", to_string(error)},
      {"retryable", llm::failure::is_retryable_status(status)},
  };
  std::optional<std::uint32_t> retry_after;
  if (const auto* attempt = std::get_if<llm::failure::UpstreamAttempt>(&f.value)) {
    body["upstream_status"] = attempt->http_status;
    if (attempt->provider_code) {
      body["provider_code"] = *attempt->provider_code;
    }
    if (attempt->error_type) {
      body["error_type"] = *attempt->error_type;
    }
    retry_after = attempt->retry_after_s;
  } else {
    core::Json kind;
    to_json(kind, std::get<llm::failure::GatewayError>(f.value).kind);
    body["gateway_kind"] = core::Value(kind);
  }
  // `StatusCode::from_u16` takes three digits.
  http::Response out =
      http::json_response(status > 999 ? 502 : status, core::json::value_text(body));
  if (retry_after) {
    out.headers.push_back({.name = "retry-after", .value = std::to_string(*retry_after)});
  }
  return out;
}

} // namespace

AppError AppError::upstream(llm::failure::AttemptFailure failure) {
  AppError out = of(Kind::Upstream, llm::failure::to_string(failure));
  out.failure = std::move(failure);
  return out;
}

AppError AppError::sqlx(const store::Error& error) {
  return of(Kind::Sqlx, store::to_string(error));
}

AppError AppError::json(const core::json::DecodeError& error) {
  return of(Kind::Json, core::json::to_string(error));
}

std::string to_string(const AppError& error) {
  if (error.kind == AppError::Kind::StreamPre) {
    return "stream pre-error: " + std::string{error.pre.code};
  }
  return std::string{shape_of(error.kind).prefix} + error.text;
}

http::Response into_response(const AppError& error) {
  core::json::StructWriter body;
  if (error.kind == AppError::Kind::StreamPre) {
    const StreamPreError& pre = error.pre;
    // A `Map` built key by key: its keys are written in byte order.
    body.begin_object().field("code").value(pre.code).field("message").value(pre.message);
    if (pre.original_user_message_id) {
      body.field("original_user_message_id").value(pre.original_user_message_id->to_string());
    }
    body.field("user_message").value(pre.user_message).end_object();
    return http::json_response(pre.status, std::move(body).text());
  }
  if (error.failure) {
    return upstream_response(error, *error.failure);
  }
  const Shape shape = shape_of(error.kind);
  // `json!({"error": .., "message": ..})`: its keys in byte order.
  body.begin_object()
      .field("error")
      .value(shape.code)
      .field("message")
      .value(to_string(error))
      .end_object();
  return http::json_response(shape.status, std::move(body).text());
}

} // namespace eros::server
