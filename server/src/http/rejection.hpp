// SPDX-License-Identifier: MIT
#pragma once

// axum 0.8.9's rejections of a request its extractors refuse: the status and the plain-text body
// (`text/plain; charset=utf-8`, no trailing newline).

#include "eros/core/json_error.hpp"
#include "eros/core/uuid.hpp"

#include <string>
#include <string_view>

namespace eros::server::http {

struct Rejection {
  unsigned status;
  std::string body;

  bool operator==(const Rejection&) const = default;
};

// `Json<T>` over a body serde_json refused, with serde_path_to_error's `path` (`path_text`'s) of
// where: a data error is 422 `Failed to deserialize the JSON body into the target type: <error>`,
// a syntax or end-of-input error 400 `Failed to parse the request body as JSON: <error>`.
Rejection json_rejection(const core::json::DecodeError& error, std::string_view path);

// `Json<T>` without a `Content-Type` of `application/json` or `application/*+json`: 415.
Rejection missing_json_content_type();

// `Path<Uuid>` whose segment `key`, percent-decoded to `value`, `Uuid::parse_str` refused: 400.
Rejection path_uuid_rejection(std::string_view key, std::string_view value,
                              const core::UuidParseError& error);

// `Query<T>` over a query serde_urlencoded refused with `error`, in the value of the field `path`,
// or in no one value when that is empty: 400.
Rejection query_rejection(std::string_view path, std::string_view error);

// A body over the 2 MiB `DefaultBodyLimit`: 413.
Rejection payload_too_large();

// A body that could not be read off the connection (it ended early, or was not well framed): 400
// `Failed to buffer the request body: error reading a body from connection`.
Rejection body_read_failed();

} // namespace eros::server::http
