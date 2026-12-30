// SPDX-License-Identifier: MIT
#include "http/response.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::http {

const std::string* Response::find(std::string_view name) const {
  const auto found =
      std::ranges::find_if(headers, [name](const Header& header) { return header.name == name; });
  return found == headers.end() ? nullptr : &found->value;
}

Response json_response(unsigned status, std::string json) {
  return {
      .status = status,
      .headers = {{.name = "content-type", .value = "application/json"}},
      .body = std::move(json),
      .stream = nullptr,
  };
}

Response text_response(unsigned status, std::string text) {
  return {
      .status = status,
      .headers = {{.name = "content-type", .value = "text/plain; charset=utf-8"}},
      .body = std::move(text),
      .stream = nullptr,
  };
}

Response empty_response(unsigned status) {
  return {.status = status, .headers = {}, .body = {}, .stream = nullptr};
}

Response rejection_response(Rejection rejection) {
  return text_response(rejection.status, std::move(rejection.body));
}

} // namespace eros::server::http
