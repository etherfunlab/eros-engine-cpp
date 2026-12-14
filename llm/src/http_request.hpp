// SPDX-License-Identifier: MIT
#pragma once

// What upstream's embedding clients do with a `reqwest::RequestBuilder` and a `Response`: post a
// JSON body with a bearer token, read a body as bytes, and write the JSON text `serde_json` writes
// for a string and a list of strings.

#include "eros/llm/error.hpp"
#include "eros/llm/http_client.hpp"
#include "eros/llm/http_error.hpp"
#include "eros/llm/http_types.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace eros::llm::detail {

// `client.post(url).headers(headers).bearer_auth(token).json(&body).send()`, `body` being the JSON
// text `serde_json::to_vec` wrote. The headers go first in their order, then `authorization`, then
// `content-type: application/json` unless `headers` named a content type. A token that makes
// `Bearer <token>` an invalid header value is a `Builder` error without a URL, before anything is
// sent.
boost::asio::awaitable<std::expected<http::Response, http::HttpError>>
post_json_bearer(http::Client client, std::string url, http::HeaderMap headers, std::string token,
                 std::string body);

// `Response::bytes()`: the rest of the body, not decoded.
boost::asio::awaitable<std::expected<std::string, http::HttpError>>
read_body(http::Response response);

// `client.post(url).bearer_auth(token).headers(headers).json(&body).send()`, `body` being the JSON
// text; with `accept`, `.header(ACCEPT, accept)` between the token and `headers`. The
// `authorization` header goes first, then `accept`; then every header of `headers`, a name that is
// already set (`authorization`, say) taking the values of `headers` in place of its own, as
// `RequestBuilder::headers` replaces them; then `content-type: application/json` unless `headers`
// named a content type. A token that makes `Bearer <token>` an invalid header value is a `Builder`
// error without a URL, before anything is sent.
boost::asio::awaitable<std::expected<http::Response, http::HttpError>>
post_json_bearer_then_headers(http::Client client, std::string url, http::HeaderMap headers,
                              std::string token, std::string body,
                              std::optional<std::string> accept = std::nullopt);

// The bounded `LlmError::Status` for a non-success embeddings response. The raw body never reaches
// the error: provider bodies are unbounded and may echo input, so they are scrubbed and capped
// first. Not streaming, and no headers are in hand at this call form: no `Retry-After` to carry.
LlmError status_error(std::uint16_t status, std::string_view body);

// A string as `serde_json` writes it: quoted and escaped.
std::string json_string(std::string_view text);

// A list of strings as `serde_json` writes it: `["a","b"]`.
std::string json_strings(std::span<const std::string> texts);

} // namespace eros::llm::detail
