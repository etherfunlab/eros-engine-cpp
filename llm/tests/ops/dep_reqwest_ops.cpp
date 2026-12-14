// SPDX-License-Identifier: MIT
// `dep.reqwest.send`: one request through the HTTP client, built as upstream builds its reqwest
// clients (connect timeout 5 s, pool idle timeout 300 s), and the reply read with `text()`. The
// shapes are described in `tools/llm-golden/src/ops/dep_reqwest.rs`.

#include "eros/core/text.hpp"
#include "eros/llm/http_client.hpp"
#include "eros/llm/http_error.hpp"

#include "support/golden_runner.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/use_future.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <expected>
#include <string>
#include <utility>

namespace eros::llm::testing {

namespace {

using core::Value;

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

OpResult send(const Value& input) {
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
  http::ClientOptions options;
  options.connect_timeout = std::chrono::seconds(5);
  options.pool_idle_timeout = std::chrono::seconds(300);
  const http::Client client{options};
  auto answer =
      boost::asio::co_spawn(io, exchange(client, std::move(request)), boost::asio::use_future);
  io.run();
  auto result = answer.get();
  if (!result) {
    return error(kind_name(result.error().kind), http::to_string(result.error()));
  }
  return ok(std::move(*result));
}

OpTable dep_reqwest_ops() {
  OpTable ops;
  ops["dep.reqwest.send"] = [](const Value& input, CaseContext&) { return send(input); };
  return ops;
}

} // namespace

TEST_CASE("golden::dep_reqwest") { run_area("dep_reqwest", dep_reqwest_ops()); }

} // namespace eros::llm::testing
