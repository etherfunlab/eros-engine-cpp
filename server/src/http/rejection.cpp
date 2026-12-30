// SPDX-License-Identifier: MIT
#include "http/rejection.hpp"

#include "eros/core/json_path.hpp"

#include <string>
#include <string_view>

namespace eros::server::http {

Rejection json_rejection(const core::json::DecodeError& error, std::string_view path) {
  const std::string detail = core::json::path_prefixed(path, error);
  if (error.category == core::json::Category::Data) {
    return Rejection{
        .status = 422,
        .body = "Failed to deserialize the JSON body into the target type: " + detail,
    };
  }
  return Rejection{.status = 400, .body = "Failed to parse the request body as JSON: " + detail};
}

Rejection missing_json_content_type() {
  return Rejection{.status = 415, .body = "Expected request with `Content-Type: application/json`"};
}

Rejection path_uuid_rejection(std::string_view key, std::string_view value,
                              const core::UuidParseError& error) {
  return Rejection{
      .status = 400,
      .body = "Invalid URL: Cannot parse `" + std::string{key} + "` with value `" +
              std::string{value} + "`: UUID parsing failed: " + error.to_string(),
  };
}

Rejection query_rejection(std::string_view path, std::string_view error) {
  return Rejection{
      .status = 400,
      .body = "Failed to deserialize query string: " +
              (path.empty() ? std::string{} : std::string{path} + ": ") + std::string{error},
  };
}

Rejection payload_too_large() {
  return Rejection{
      .status = 413,
      .body = "Failed to buffer the request body: length limit exceeded",
  };
}

Rejection body_read_failed() {
  return Rejection{
      .status = 400,
      .body = "Failed to buffer the request body: error reading a body from connection",
  };
}

} // namespace eros::server::http
