// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `error.rs`: the error a handler returns, and the response it becomes. Bodies are
// `Json(Value)`, so their keys are in byte order.

#include "http/response.hpp"

#include "eros/core/json_error.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/store/error.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server {

// `StreamPreError`: an error of the stream routes before the stream starts. Its body is `code`,
// `message` and `user_message`, with `original_user_message_id` when set; its Display is `code`.
struct StreamPreError {
  unsigned status = 500;
  std::string_view code;
  std::string message;
  std::string user_message;
  std::optional<core::Uuid> original_user_message_id;

  bool operator==(const StreamPreError&) const = default;
};

// `AppError`.
struct AppError {
  enum class Kind : std::uint8_t {
    NotFound,
    Unauthorized,
    BadRequest,
    Forbidden,
    Conflict,
    Unprocessable,
    NotImplemented,
    TooManyRequests,
    // A provider's failure, answered with the provider's own status. Work that is nothing without
    // one call returns it: a composer's route, a message she starts. A chat turn has its own ways
    // to go on.
    Upstream,
    Internal,
    // `#[error(transparent)]` over `sqlx::Error`.
    Sqlx,
    // `#[error(transparent)]` over `serde_json::Error`.
    Json,
    StreamPre,
  };

  Kind kind = Kind::Internal;
  // The `String` the variant holds; for `Sqlx` and `Json` the Display of the error it wraps.
  std::string text;
  // `StreamPre`'s error.
  StreamPreError pre;
  // `Upstream`'s failure, set for that kind alone.
  std::optional<llm::failure::AttemptFailure> failure;

  static AppError not_found(std::string s) { return of(Kind::NotFound, std::move(s)); }
  static AppError unauthorized(std::string s) { return of(Kind::Unauthorized, std::move(s)); }
  static AppError bad_request(std::string s) { return of(Kind::BadRequest, std::move(s)); }
  static AppError forbidden(std::string s) { return of(Kind::Forbidden, std::move(s)); }
  static AppError conflict(std::string s) { return of(Kind::Conflict, std::move(s)); }
  static AppError unprocessable(std::string s) { return of(Kind::Unprocessable, std::move(s)); }
  static AppError not_implemented(std::string s) { return of(Kind::NotImplemented, std::move(s)); }
  static AppError too_many_requests(std::string s) {
    return of(Kind::TooManyRequests, std::move(s));
  }
  static AppError upstream(llm::failure::AttemptFailure failure);
  static AppError internal(std::string s) { return of(Kind::Internal, std::move(s)); }
  // `AppError::Sqlx`, from the `?` on a repository call.
  static AppError sqlx(const store::Error& error);
  // `AppError::Json`, from the `?` on a serde_json call.
  static AppError json(const core::json::DecodeError& error);
  static AppError stream_pre(StreamPreError error) {
    AppError out = of(Kind::StreamPre, {});
    out.pre = std::move(error);
    return out;
  }

  bool operator==(const AppError&) const = default;

private:
  static AppError of(Kind kind, std::string text) {
    AppError out;
    out.kind = kind;
    out.text = std::move(text);
    return out;
  }
};

// thiserror's Display: the variant's prefix and text (`not found: <s>`), the wrapped error's own
// text for `Sqlx` and `Json`, and `stream pre-error: <code>`.
std::string to_string(const AppError& error);

// `IntoResponse`: a stream pre-error's status and body; a provider's failure under its own status
// with `error` `upstream`, what the provider or the gateway said, `retryable`, and the provider's
// `retry-after`; otherwise the variant's status and `{"error": <code>, "message": <Display>}`, 500
// `internal` for `Internal`, `Sqlx` and `Json`.
http::Response into_response(const AppError& error);

} // namespace eros::server
