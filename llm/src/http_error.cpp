// SPDX-License-Identifier: MIT
#include "eros/llm/http_error.hpp"

#include "eros/llm/http_types.hpp"

#include <string>
#include <utility>

namespace eros::llm::http {

HttpError HttpError::without_url() const {
  HttpError stripped = *this;
  stripped.url = std::nullopt;
  return stripped;
}

std::string to_string(const HttpError& error) {
  std::string text;
  switch (error.kind) {
  case HttpError::Kind::Builder:
    text = "builder error";
    break;
  case HttpError::Kind::Request:
    text = "error sending request";
    break;
  case HttpError::Kind::Body:
    text = "request or response body error";
    break;
  case HttpError::Kind::Decode:
    text = "error decoding response body";
    break;
  case HttpError::Kind::Redirect:
    text = "error following redirect";
    break;
  case HttpError::Kind::Upgrade:
    text = "error upgrading connection";
    break;
  case HttpError::Kind::Status:
    text = std::string{error.status >= 400 && error.status < 500 ? "HTTP status client error"
                                                                 : "HTTP status server error"} +
           " (" + status_display(error.status) + ")";
    break;
  }
  if (error.url) {
    text += " for url (" + *error.url + ")";
  }
  return text;
}

} // namespace eros::llm::http
