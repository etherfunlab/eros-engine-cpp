// SPDX-License-Identifier: MIT
// Unit tests of what the `openrouter_stream` goldens cannot reach: an idle bound shorter than the
// real 45 s, and a stream dropped while its read is in flight. The request-level behaviour is in
// the goldens `golden::openrouter_stream` and `golden::openrouter_stream_slow`.

#include "eros/llm/openrouter.hpp"

#include "openrouter_internal.hpp"

#include "eros/core/json.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/openrouter_types.hpp"

#include "support/fake_provider.hpp"
#include "support/golden_runner.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/use_future.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::openrouter {

namespace {

using core::Value;
using testing::EnvGuard;
using testing::FakeProvider;

using Item = std::expected<DeltaChunk, LlmError>;

ChatRequest hi(std::string model) {
  ChatRequest request;
  request.model = std::move(model);
  request.messages.push_back(ChatMessage{.role = "user", .content = "hi"});
  request.max_tokens = 16;
  return request;
}

// A fake whose chat completions stream one frame and then stall with the connection open.
Value stalling_script() {
  return Value::parse(R"({"rules": [{
    "match": {"path": "/api/v1/chat/completions"},
    "times": 1,
    "respond": {
      "status": 200,
      "chunks": [{"data": "data: {\"choices\":[{\"delta\":{\"content\":\"前\"}}]}\n\n"}],
      "end": "stall"
    }
  }]})");
}

template <class T> T run(boost::asio::io_context& io, boost::asio::awaitable<T> task) {
  auto answer = boost::asio::co_spawn(io, std::move(task), boost::asio::use_future);
  io.restart();
  io.run();
  return answer.get();
}

// The first `n` items of a stream opened with the idle bound `idle` (fewer when it ends sooner),
// the stream dropped after.
boost::asio::awaitable<std::expected<std::vector<Item>, LlmError>>
first_items(OpenRouterClient client, ChatRequest request, std::chrono::nanoseconds idle,
            std::size_t n) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto opened =
      co_await detail::StreamProbe::execute_stream_with_idle(client, std::move(request), idle);
  if (!opened) {
    co_return std::unexpected(std::move(opened.error()));
  }
  std::vector<Item> items;
  while (items.size() < n) {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
    auto item = co_await opened->next();
    if (!item) {
      break;
    }
    items.push_back(*std::move(item));
  }
  co_return items;
}

} // namespace

TEST_CASE("openrouter::idle timeout classifies as IdleTimeout") {
  const EnvGuard clean({});
  const FakeProvider fake(stalling_script());
  boost::asio::io_context io;
  const auto client =
      OpenRouterClient::with_base_url("test-key", fake.base_url() + "/api/v1/chat/completions");
  const auto started = std::chrono::steady_clock::now();
  const auto items =
      run(io, first_items(client, hi("x-ai/grok-4-fast"), std::chrono::milliseconds(200), 2));
  const auto waited = std::chrono::steady_clock::now() - started;
  REQUIRE(items.has_value());
  REQUIRE(items->size() == 2);
  const Item& frame = (*items)[0];
  REQUIRE(frame.has_value());
  CHECK(frame->content == std::optional<std::string>{"前"});
  const Item& timeout = (*items)[1];
  REQUIRE_FALSE(timeout.has_value());
  const LlmError& e = timeout.error();
  const auto* stream = std::get_if<LlmError::Stream>(&e.value);
  REQUIRE(stream != nullptr);
  CHECK(stream->_0 == "Transport error: openrouter stream idle timeout: no bytes for 0s");
  const auto failure = failure::AttemptFailure::from_llm_error("chat", "x-ai/grok-4-fast", e);
  const auto* gateway = std::get_if<failure::GatewayError>(&failure.value);
  REQUIRE(gateway != nullptr);
  CHECK(gateway->kind == failure::GatewayKind::IdleTimeout);
  CHECK(waited >= std::chrono::milliseconds(200));
  CHECK(waited < std::chrono::seconds(10));
}

TEST_CASE("openrouter::a DeltaStream destroyed mid-stream leaves the client usable") {
  const EnvGuard clean({});
  const FakeProvider fake(stalling_script());
  boost::asio::io_context io;
  const auto client =
      OpenRouterClient::with_base_url("test-key", fake.base_url() + "/api/v1/chat/completions");
  // The frame, then the idle timeout, which leaves the read in flight against the stall; the
  // stream is dropped with it. `run` returns only once that read is cancelled: an open read is
  // work that would keep the context running.
  const auto first =
      run(io, first_items(client, hi("x-ai/grok-4-fast"), std::chrono::milliseconds(200), 2));
  REQUIRE(first.has_value());
  REQUIRE(first->size() == 2);
  REQUIRE_FALSE((*first)[1].has_value());
  // The stall rule is used up: the next request gets the default streamed answer, on another
  // connection: the id from its header, the reply, and the closing frame.
  const auto second = run(io, first_items(client, hi("x-ai/grok-4-fast"), STREAM_IDLE_TIMEOUT, 3));
  REQUIRE(second.has_value());
  std::string reply;
  REQUIRE(second->size() == 3);
  for (const Item& item : *second) {
    REQUIRE(item.has_value());
    reply += item->content.value_or("");
  }
  CHECK(reply == "echo: hi");
  const auto requests = fake.requests();
  REQUIRE(requests.size() == 2);
  CHECK(requests[0].at("conn") != requests[1].at("conn"));
}

} // namespace eros::llm::openrouter
