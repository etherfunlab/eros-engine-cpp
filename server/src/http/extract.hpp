// SPDX-License-Identifier: MIT
#pragma once

// axum 0.8.9's `Json<T>` extractor: the content type is checked first, then the body is read under
// the 2 MiB limit, then it is decoded as `Json::from_bytes` decodes it. Also the path's parameters
// and what the `Accept` headers ask for.

#include "http/rejection.hpp"
#include "http/router.hpp"

#include "eros/core/json_read.hpp"
#include "eros/core/uuid.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/beast/http/message.hpp>

#include <array>
#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::http {

// axum's `json_content_type`: the first `Content-Type` is visible ASCII, parses as mime 0.3.17
// parses a media type, and is `application/json` or `application/<anything>+json`, parameters
// allowed.
bool json_content_type(const boost::beast::http::request_header<>& head);

// `wants_stream` (upstream's `routes/dto.rs`): whether a request asks for the event stream of a
// route that can answer either way: `stream` is true in its body, or an `Accept` names
// `text/event-stream`, with no `q` of zero. `*/*` does not ask for it.
bool wants_stream(const boost::beast::http::request_header<>& head, bool body_flag);

// The content type, then `Request::read_body`: the body's bytes, or the rejection of the first
// step that refuses.
boost::asio::awaitable<std::expected<std::string, Rejection>> json_body(Request request);

// percent_encoding's `percent_decode`: `%` and two hex digits is a byte, any other `%` itself.
std::string percent_decode(std::string_view text);

// axum's `Path<Uuid>` for the route parameter `key`: the segment percent-decoded, then parsed. A
// decoded segment that is not UTF-8 is 400 `Invalid URL: Invalid UTF-8 in `<key>``; one the uuid
// crate refuses is `path_uuid_rejection`.
std::expected<core::Uuid, Rejection> path_uuid(const Request& request, std::string_view key);
// `Path<(Uuid, Uuid)>`, for a route with two parameters: both are checked for UTF-8, in path
// order, before the first is parsed.
std::expected<std::pair<core::Uuid, core::Uuid>, Rejection>
path_uuids(const Request& request, std::string_view first, std::string_view second);
// `Path<(Uuid, Uuid, Uuid)>`, the same way.
std::expected<std::array<core::Uuid, 3>, Rejection> path_uuids(const Request& request,
                                                               std::string_view first,
                                                               std::string_view second,
                                                               std::string_view third);

// `Json::<T>::from_bytes`: `serde_path_to_error::deserialize` over `from_slice`, then `end()`.
template <class T>
std::expected<T, Rejection> decode_json(std::string_view body, T (*read)(core::json::JsonReader&)) {
  auto value = core::json::from_slice_with_path(body, read);
  if (!value) {
    return std::unexpected(json_rejection(value.error().error, value.error().path));
  }
  return std::move(*value);
}

} // namespace eros::server::http
