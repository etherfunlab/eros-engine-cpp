// SPDX-License-Identifier: MIT
#include "http_request.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_write.hpp"
#include "eros/llm/http_client.hpp"
#include "eros/llm/http_error.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace eros::llm::detail {

namespace {

// `RequestBuilder::json`: `content-type: application/json` unless the request has one; then
// `send`.
boost::asio::awaitable<std::expected<http::Response, http::HttpError>>
send_json(http::Client client, http::Request request) {
  if (request.headers.get("content-type") == nullptr) {
    request.headers.insert("content-type", "application/json");
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await client.send(std::move(request));
}

} // namespace

boost::asio::awaitable<std::expected<http::Response, http::HttpError>>
post_json_bearer(http::Client client, std::string url, http::HeaderMap headers, std::string token,
                 std::string body) {
  http::Request request{
      .method = "POST",
      .url = std::move(url),
      .headers = std::move(headers),
      .body = std::move(body),
  };
  std::string authorization = "Bearer " + token;
  if (!http::is_valid_header_value(authorization)) {
    co_return std::unexpected(http::HttpError{.kind = http::HttpError::Kind::Builder});
  }
  request.headers.append("authorization", std::move(authorization));
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `send_json`.
  co_return co_await send_json(std::move(client), std::move(request));
}

boost::asio::awaitable<std::expected<http::Response, http::HttpError>>
post_json_bearer_then_headers(http::Client client, std::string url, http::HeaderMap headers,
                              std::string token, std::string body,
                              std::optional<std::string> accept) {
  http::Request request{
      .method = "POST",
      .url = std::move(url),
      .headers = {},
      .body = std::move(body),
  };
  std::string authorization = "Bearer " + token;
  if (!http::is_valid_header_value(authorization)) {
    co_return std::unexpected(http::HttpError{.kind = http::HttpError::Kind::Builder});
  }
  request.headers.append("authorization", std::move(authorization));
  if (accept) {
    request.headers.append("accept", std::move(*accept));
  }
  // `replace_headers`: the first value of a name replaces what the request holds under it, the
  // rest of that name's values follow it.
  const std::string* previous = nullptr;
  for (const auto& [name, value] : headers.entries()) {
    if (previous != nullptr && *previous == name) {
      request.headers.append(name, value);
    } else {
      request.headers.insert(name, value);
    }
    previous = &name;
  }
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `send_json`.
  co_return co_await send_json(std::move(client), std::move(request));
}

boost::asio::awaitable<std::expected<std::string, http::HttpError>>
read_body(http::Response response) {
  std::string body;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  while (true) {
    auto next = co_await response.chunk();
    if (!next) {
      co_return std::unexpected(next.error());
    }
    if (!next->has_value()) {
      co_return body;
    }
    body += **next;
  }
}

LlmError status_error(std::uint16_t status, std::string_view body) {
  LlmError::Status failure{
      ._0 = status,
      ._1 = openrouter::parse_error_body(body),
      ._2 = std::nullopt,
  };
  return LlmError{std::move(failure)};
}

std::string json_string(std::string_view text) {
  return core::json::value_text(core::Value(std::string{text}));
}

std::string json_strings(std::span<const std::string> texts) {
  std::string out = "[";
  for (std::size_t i = 0; i < texts.size(); ++i) {
    if (i != 0) {
      out += ',';
    }
    out += json_string(texts[i]);
  }
  return out + "]";
}

} // namespace eros::llm::detail
