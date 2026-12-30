// SPDX-License-Identifier: MIT
#pragma once

// A response as axum 0.8.9 hands it to hyper 1.11.1: the status, the headers in the order hyper
// writes them, and a body that is either whole or a stream of server-sent events. hyper adds the
// framing headers and `date` when it writes the head (`server.hpp`).

#include "http/rejection.hpp"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::http {

namespace detail {
struct SseChannel;
} // namespace detail

struct Header {
  // In lower case, as hyper writes every name.
  std::string name;
  std::string value;

  bool operator==(const Header&) const = default;
};

struct Response {
  unsigned status = 200;
  std::vector<Header> headers;
  std::string body;
  // Set for a server-sent event stream (`sse.hpp`), whose frames are the body.
  std::shared_ptr<detail::SseChannel> stream;

  // The first value of a header of that name.
  [[nodiscard]] const std::string* find(std::string_view name) const;
};

// `Json(value)` once the core writer has written `json`: `content-type: application/json`.
Response json_response(unsigned status, std::string json);

// A `String` body: `content-type: text/plain; charset=utf-8`.
Response text_response(unsigned status, std::string text);

// A bare status: no header, no body.
Response empty_response(unsigned status);

// An extractor's rejection, a plain-text body.
Response rejection_response(Rejection rejection);

} // namespace eros::server::http
