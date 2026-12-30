// SPDX-License-Identifier: MIT
#include "error.hpp"

#include "eros/core/json_error.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/store/error.hpp"

#include <string>
#include <string_view>
#include <utility>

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

} // namespace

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
