// SPDX-License-Identifier: MIT
// Unit tests of what the `openrouter_stream` goldens cannot reach: an idle bound shorter than the
// real 45 s, a stream dropped while its read is in flight, and one client shared by streams and
// requests on four threads. The request-level behaviour is in the goldens
// `golden::openrouter_stream` and `golden::openrouter_stream_slow`.

#include "eros/llm/openrouter.hpp"

#include "openrouter_internal.hpp"

#include "eros/core/json.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/http_client.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/llm/provider.hpp"

#include "support/fake_provider.hpp"
#include "support/golden_runner.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/socket_base.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/system/system_error.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <future>
#include <optional>
#include <string>
#include <unordered_map>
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

namespace {

namespace asio = boost::asio;
using namespace std::chrono_literals;

// What one stream of the shared-client test does once its frame has arrived.
enum class Drop : std::uint8_t {
  // Reads on into the idle timeout, then drops the stream with its read in flight.
  AfterIdleTimeout,
  // Cancels a `next()` after 20 ms, then drops the stream.
  AfterCancelledNext,
  // Drops the stream at once.
  AtOnce,
};

// Opens a stream that sends one frame and stalls, and drops it as `drop` says; true when every
// step went as it should.
asio::awaitable<bool> dropped_stream(OpenRouterClient client, Drop drop) {
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model the frame.
  auto opened = co_await detail::StreamProbe::execute_stream_with_idle(client, hi("m@fake"), 100ms);
  if (!opened) {
    co_return false;
  }
  // The head, which carries the generation id minted for the BYOK hop, then the frame.
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
  auto head = co_await opened->next();
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
  auto frame = co_await opened->next();
  if (!head || !head->has_value() || !frame || !frame->has_value() ||
      (*frame)->content != std::optional<std::string>{"前"}) {
    co_return false;
  }
  switch (drop) {
  case Drop::AfterIdleTimeout: {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
    auto timeout = co_await opened->next();
    co_return timeout && !timeout->has_value();
  }
  case Drop::AfterCancelledNext: {
    // A coroutine that bounds a call with `cancel_after` runs on a strand: the caller spawns it on
    // one.
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
    const auto executor = co_await asio::this_coro::executor;
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
    auto [thrown, item] = co_await asio::co_spawn(
        executor, opened->next(), asio::cancel_after(20ms, asio::as_tuple(asio::use_awaitable)));
    co_return thrown != nullptr;
  }
  case Drop::AtOnce:
    co_return true;
  }
  co_return false;
}

// Reads a default streamed answer to its end; its text.
asio::awaitable<std::string> whole_reply(OpenRouterClient client) {
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
  auto opened = co_await client.execute_stream(hi("m@fake"));
  if (!opened) {
    co_return "open failed: " + to_string(opened.error());
  }
  std::string reply;
  while (true) {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
    auto item = co_await opened->next();
    if (!item) {
      co_return reply;
    }
    if (!item->has_value()) {
      co_return "item failed: " + to_string(item->error());
    }
    reply += (*item)->content.value_or("");
  }
}

// How one plain request ended.
enum class Ended : std::uint8_t { Answered, TimedOut, OtherError };

asio::awaitable<Ended> plain_request(http::Client client, std::string url) {
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
  auto response = co_await client.send(
      http::Request{.method = "POST", .url = std::move(url), .headers = {}, .body = "{}"});
  if (!response) {
    co_return response.error().timeout ? Ended::TimedOut : Ended::OtherError;
  }
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
  const auto text = co_await response->text();
  co_return text && response->status() == 200 ? Ended::Answered : Ended::OtherError;
}

} // namespace

TEST_CASE("openrouter::one client shared by streams and requests on four threads") {
  constexpr int ROUNDS = 3;
  constexpr int STREAMS = 24;
  constexpr int REQUESTS = 16;
  const EnvGuard clean({});
  const FakeProvider fake{Value::parse(R"({"rules": [{
    "match": {"path": "/api/v1/chat/completions"},
    "times": )" + std::to_string(ROUNDS * STREAMS) +
                                       R"(,
    "respond": {
      "status": 200,
      "chunks": [{"data": "data: {\"choices\":[{\"delta\":{\"content\":\"前\"}}]}\n\n"}],
      "end": "stall"
    }
  }]})"),
                          true};
  // A listener that never answers: a TLS handshake with it runs into the connect timeout.
  asio::io_context listener_io;
  asio::ip::tcp::acceptor mute{listener_io, {asio::ip::address_v4::loopback(), 0}};
  mute.listen(asio::socket_base::max_listen_connections);
  const std::string mute_url = "https://127.0.0.1:" + std::to_string(mute.local_endpoint().port());

  // The thread pool outlives every client and stream: a pooled connection belongs to it.
  asio::thread_pool threads{4};
  {
    http::ClientOptions options;
    options.connect_timeout = 1s;
    options.proxies_from_env = false;
    options.extra_ca_file =
        std::filesystem::path{EROS_REPO_ROOT} / "tools" / "fake-provider" / "testdata" / "ca.pem";
    const http::Client http{options};
    std::unordered_map<std::string, provider::ProviderEndpoint> providers;
    providers["fake"] = provider::ProviderEndpoint{
        .base_url = fake.base_url() + "/api/v1/chat/completions",
        .api_key = "test-key",
        .headers = {},
        .body_rules = {},
    };
    const auto client = OpenRouterClient::byok(http, std::move(providers));

    int timed_out = 0;
    for (int round = 0; round < ROUNDS; ++round) {
      INFO("round " << round);
      std::vector<std::future<bool>> streams;
      streams.reserve(STREAMS);
      for (int i = 0; i < STREAMS; ++i) {
        const auto drop = static_cast<Drop>(i % 3);
        // Half on a strand of their own, half on the pool's executor as it is.
        if (drop == Drop::AfterCancelledNext || i % 2 == 0) {
          streams.push_back(asio::co_spawn(asio::make_strand(threads), dropped_stream(client, drop),
                                           asio::use_future));
        } else {
          streams.push_back(
              asio::co_spawn(threads, dropped_stream(client, drop), asio::use_future));
        }
      }
      std::vector<std::future<Ended>> requests;
      requests.reserve(REQUESTS);
      for (int i = 0; i < REQUESTS; ++i) {
        const std::string url = i % 2 == 0 ? fake.base_url() + "/v1/embeddings" : mute_url;
        requests.push_back(asio::co_spawn(threads, plain_request(http, url), asio::use_future));
      }
      for (auto& stream : streams) {
        CHECK(stream.get());
      }
      for (std::size_t i = 0; i < requests.size(); ++i) {
        const Ended ended = requests[i].get();
        if (i % 2 == 0) {
          CHECK(ended == Ended::Answered);
        } else {
          // A listen backlog that is full refuses instead.
          CHECK(ended != Ended::Answered);
          timed_out += ended == Ended::TimedOut ? 1 : 0;
        }
      }
    }
    CHECK(timed_out > 0);

    // The stall rule is used up: every stream now gets the whole default answer.
    std::vector<std::future<std::string>> replies;
    replies.reserve(STREAMS);
    for (int i = 0; i < STREAMS; ++i) {
      replies.push_back(asio::co_spawn(threads, whole_reply(client), asio::use_future));
    }
    for (auto& reply : replies) {
      CHECK(reply.get() == "echo: hi");
    }
  }
  threads.join();
}

namespace {

// Takes a stream's first item, makes the call for its second, destroys the stream, and only then
// awaits that call; true when it threw `operation_aborted` instead of reading.
asio::awaitable<bool> next_after_destruction(OpenRouterClient client) {
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model the frame.
  auto opened = co_await detail::StreamProbe::execute_stream_with_idle(client, hi("m"), 1h);
  if (!opened) {
    co_return false;
  }
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
  auto frame = co_await opened->next();
  if (!frame || !frame->has_value()) {
    co_return false;
  }
  auto pending = opened->next();
  opened = std::unexpected(LlmError{LlmError::Config{"dropped"}});
  // The destructor's cancellation runs before the call starts.
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
  const auto executor = co_await asio::this_coro::executor;
  asio::steady_timer wait{executor, 20ms};
  co_await wait.async_wait(asio::use_awaitable);
  try {
    co_await std::move(pending);
  } catch (const boost::system::system_error& e) {
    co_return e.code() == asio::error::operation_aborted;
  }
  co_return false;
}

} // namespace

TEST_CASE("openrouter::a next() awaited after its stream is destroyed reads nothing") {
  const EnvGuard clean({});
  const FakeProvider fake(stalling_script());
  boost::asio::io_context io;
  const auto client =
      OpenRouterClient::with_base_url("test-key", fake.base_url() + "/api/v1/chat/completions");
  auto answer = asio::co_spawn(io, next_after_destruction(client), asio::use_future);
  // A read started against the stall would keep the run going for the hour of its idle bound.
  io.run_for(3s);
  REQUIRE(answer.wait_for(0s) == std::future_status::ready);
  REQUIRE(answer.get());
}

} // namespace eros::llm::openrouter
