// SPDX-License-Identifier: MIT
#include "support/reqwest_case.hpp"

#include "eros/core/text.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/use_future.hpp>

#include <cstdlib>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace eros::llm::testing {

namespace {

using core::Value;

boost::asio::awaitable<std::expected<Value, http::HttpError>> exchange(http::Client client,
                                                                       http::Request request) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto response = co_await client.send(std::move(request));
  if (!response) {
    co_return std::unexpected(response.error());
  }
  Value headers = Value::array();
  for (const auto& [name, value] : response->headers().entries()) {
    headers.push_back(Value::array({name, core::from_utf8_lossy(value)}));
  }
  const auto status = response->status();
  auto text = co_await response->text();
  if (!text) {
    co_return std::unexpected(text.error());
  }
  co_return Value::object({{"status", status}, {"headers", std::move(headers)}, {"text", *text}});
}

} // namespace

const char* kind_name(http::HttpError::Kind kind) {
  switch (kind) {
  case http::HttpError::Kind::Builder:
    return "Builder";
  case http::HttpError::Kind::Request:
    return "Request";
  case http::HttpError::Kind::Redirect:
    return "Redirect";
  case http::HttpError::Kind::Status:
    return "Status";
  case http::HttpError::Kind::Body:
    return "Body";
  case http::HttpError::Kind::Decode:
    return "Decode";
  case http::HttpError::Kind::Upgrade:
    return "Upgrade";
  }
  return "Upgrade";
}

void rewrite_env(const Value& input) {
  if (!input.contains("env_rewrite")) {
    return;
  }
  for (const auto& [name, template_value] : input.at("env_rewrite").items()) {
    // The runner's environment guard saved this variable and puts it back after the case; no op
    // runs on another thread. NOLINTNEXTLINE(concurrency-mt-unsafe)
    const char* current = std::getenv(name.c_str());
    if (current == nullptr) {
      throw std::runtime_error("env_rewrite of " + name + ", which env does not set");
    }
    std::string authority{current};
    if (const auto scheme_end = authority.find("://"); scheme_end != std::string::npos) {
      authority.erase(0, scheme_end + 3);
    }
    std::string value = template_value.get<std::string>();
    constexpr std::string_view PLACEHOLDER = "{authority}";
    for (auto at = value.find(PLACEHOLDER); at != std::string::npos;
         at = value.find(PLACEHOLDER, at + authority.size())) {
      value.replace(at, PLACEHOLDER.size(), authority);
    }
    // NOLINTNEXTLINE(concurrency-mt-unsafe): as above.
    ::setenv(name.c_str(), value.c_str(), 1);
  }
}

std::expected<Value, http::HttpError>
send_case_request(const Value& input, const std::function<http::Client()>& make_client) {
  http::Request request{
      .method = input.value("method", "POST"),
      .url = input.at("url").get<std::string>(),
      .headers = {},
      .body = input.value("body", ""),
  };
  if (input.contains("userinfo")) {
    const auto at = request.url.find("://") + 3;
    request.url.insert(at, input.at("userinfo").get<std::string>() + "@");
  }
  if (input.contains("headers")) {
    for (const Value& pair : input.at("headers")) {
      request.headers.append(pair.at(0).get<std::string>(), pair.at(1).get<std::string>());
    }
  }
  boost::asio::io_context io;
  const http::Client client = make_client();
  auto answer =
      boost::asio::co_spawn(io, exchange(client, std::move(request)), boost::asio::use_future);
  io.run();
  return answer.get();
}

OpResult reqwest_outcome(std::expected<Value, http::HttpError> answer) {
  if (!answer) {
    return error(kind_name(answer.error().kind), http::to_string(answer.error()));
  }
  return ok(std::move(*answer));
}

} // namespace eros::llm::testing
