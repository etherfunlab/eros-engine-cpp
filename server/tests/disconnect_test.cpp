// SPDX-License-Identifier: MIT
// What a client's leaving ends, and what it does not.

#include "cancelled.hpp"
#include "http/response.hpp"
#include "http/router.hpp"
#include "http/sse.hpp"
#include "support/http_server.hpp"
#include "task.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/http/verb.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <format>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace http = eros::server::http;
using boost::beast::http::verb;
using eros::server::testing::Client;
using eros::server::testing::dechunk;
using eros::server::testing::TestServer;
using eros::server::testing::without_date;
using namespace std::chrono_literals;

// How far the work of a request has come.
struct Seen {
  std::atomic<int> started = 0;
  // It ran to its end.
  std::atomic<int> finished = 0;
  // What it held is free again.
  std::atomic<int> freed = 0;
};

// Something the work holds, as a stream slot is.
struct Slot {
  explicit Slot(Seen& seen) : seen(&seen) {}
  Slot(const Slot&) = delete;
  Slot& operator=(const Slot&) = delete;
  Slot(Slot&&) = delete;
  Slot& operator=(Slot&&) = delete;
  ~Slot() { ++seen->freed; }

  Seen* seen;
};

asio::awaitable<void> work(Seen* seen, std::chrono::milliseconds length) {
  const Slot slot(*seen);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  asio::steady_timer timer(co_await asio::this_coro::executor, length);
  ++seen->started;
  co_await timer.async_wait(asio::use_awaitable);
  ++seen->finished;
}

// A handler that reads the body, works for `length` and says so.
http::Handler works(Seen& seen, std::chrono::milliseconds length) {
  return [&seen, length](http::Request request) -> asio::awaitable<http::Response> {
    std::ignore = co_await request.read_body();
    co_await work(&seen, length);
    co_return http::text_response(200, "done");
  };
}

// Waits until `count` is `value`, for two seconds at most.
bool reaches(const std::atomic<int>& count, int value) {
  for (int i = 0; i < 400 && count != value; ++i) {
    std::this_thread::sleep_for(5ms);
  }
  return count == value;
}

constexpr std::string_view kGet = "GET /slow HTTP/1.1\r\nhost: localhost\r\n\r\n";
constexpr std::string_view kPost =
    "POST /slow HTTP/1.1\r\nhost: localhost\r\ncontent-length: 3\r\n\r\n";

} // namespace

TEST_CASE("disconnect::a client that leaves cancels its handler") {
  Seen seen;
  http::Router router;
  router.add(verb::get, "/slow", works(seen, 5s));
  router.add(verb::post, "/slow", works(seen, 5s));
  const TestServer server(std::move(router));

  Client none(server.port());
  none.send(kGet);
  REQUIRE(reaches(seen.started, 1));
  none.close();
  CHECK(reaches(seen.freed, 1));

  // A body that comes after the handler has asked for it.
  Client body(server.port());
  body.send(kPost);
  std::this_thread::sleep_for(50ms);
  body.send("abc");
  REQUIRE(reaches(seen.started, 2));
  body.close();
  CHECK(reaches(seen.freed, 2));
  CHECK(seen.finished == 0);
}

// hyper reads the end of what the client sends as its leaving: no response follows, and a request
// that comes with it is not even handled.
TEST_CASE("disconnect::a client that ends its sending side is gone") {
  Seen seen;
  http::Router router;
  router.add(verb::get, "/slow", works(seen, 5s));
  const TestServer server(std::move(router));

  Client client(server.port());
  client.send(kGet);
  REQUIRE(reaches(seen.started, 1));
  client.finish();
  CHECK(client.read_to_end().empty());
  CHECK(reaches(seen.freed, 1));
  CHECK(seen.finished == 0);
}

// The watch reads on past the request; what it finds is the next one.
TEST_CASE("disconnect::the watch loses no bytes") {
  Seen seen;
  http::Router router;
  router.add(verb::get, "/slow", works(seen, 100ms));
  router.add(verb::post, "/slow", works(seen, 100ms));
  const TestServer server(std::move(router));
  Client client(server.port());
  const auto answered = [&] {
    return client.read_head().starts_with("HTTP/1.1 200 OK\r\n") && client.read(4) == "done";
  };

  client.send(kGet);
  REQUIRE(reaches(seen.started, 1));
  // The next request, in pieces: in the middle of its head, then of its body.
  client.send(kPost.substr(0, 7));
  CHECK(answered());
  client.send(kPost.substr(7));
  client.send("a");
  std::this_thread::sleep_for(20ms);
  client.send("bc");
  REQUIRE(reaches(seen.started, 2));
  client.send(kGet);
  client.send(kGet);
  CHECK(answered());
  CHECK(answered());
  CHECK(answered());
  // And with nothing sent early.
  client.send(kGet);
  CHECK(answered());
  CHECK(seen.finished == 5);
  CHECK(seen.freed == 5);
}

TEST_CASE("disconnect::a client that leaves cancels the stream's producer") {
  Seen seen;
  http::Router router;
  router.add(verb::get, "/slow", [&seen](http::Request) -> asio::awaitable<http::Response> {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `work`.
    const auto executor = co_await asio::this_coro::executor;
    co_return http::sse_response(executor, [&seen](http::SseSink sink) -> asio::awaitable<void> {
      sink.send(R"("first")");
      co_await work(&seen, 5s);
      sink.send(R"("last")");
    });
  });
  const TestServer server(std::move(router));

  for (int i = 1; i <= 2; ++i) {
    Client client(server.port());
    client.send(kGet);
    client.read_head();
    client.read_until("data: \"first\"\n\n\r\n");
    REQUIRE(reaches(seen.started, i));
    if (i == 1) {
      client.close();
    } else {
      client.finish();
      CHECK(client.read_to_end().empty());
    }
    CHECK(reaches(seen.freed, i));
  }
  CHECK(seen.finished == 0);
}

TEST_CASE("disconnect::a producer's stream ends when it returns") {
  Seen seen;
  http::Router router;
  router.add(verb::get, "/slow", [&seen](http::Request) -> asio::awaitable<http::Response> {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `work`.
    const auto executor = co_await asio::this_coro::executor;
    // What the producer holds goes with it.
    const auto slot = std::make_shared<Slot>(seen);
    co_return http::sse_response(executor,
                                 [&seen, slot](http::SseSink sink) -> asio::awaitable<void> {
                                   sink.send("1");
                                   co_await work(&seen, 20ms);
                                   sink.send("2");
                                 });
  });
  const TestServer server(std::move(router));
  Client client(server.port());
  for (int i = 1; i <= 2; ++i) {
    client.send(kGet);
    client.read_head();
    CHECK(dechunk(client.read_chunked()) == "data: 1\n\ndata: 2\n\n");
    CHECK(reaches(seen.freed, 2 * i));
  }
  // A `HEAD` request's stream is dropped unread.
  client.send("HEAD /slow HTTP/1.1\r\nhost: localhost\r\n\r\n");
  CHECK(client.read_head().starts_with("HTTP/1.1 200 OK\r\n"));
  CHECK(reaches(seen.freed, 5));
  CHECK(seen.started == 2);
}

// A stream that panics takes its connection with it: what was sent before stands, the last chunk
// never comes.
TEST_CASE("disconnect::a producer that throws ends the connection") {
  http::Router router;
  router.add(verb::get, "/slow", [](http::Request) -> asio::awaitable<http::Response> {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `work`.
    const auto executor = co_await asio::this_coro::executor;
    co_return http::sse_response(executor, [](http::SseSink sink) -> asio::awaitable<void> {
      sink.send("1");
      throw std::runtime_error("a producer's panic");
      co_return;
    });
  });
  std::ostringstream panics;
  std::streambuf* const before = std::cerr.rdbuf(panics.rdbuf());
  {
    const TestServer server(std::move(router));
    Client client(server.port());
    client.send(kGet);
    client.read_head();
    CHECK(client.read_to_end() == "9\r\ndata: 1\n\n\r\n");
  }
  std::cerr.rdbuf(before);
  CHECK(panics.str().contains("a producer's panic"));
}

namespace {

// Sends `request` for a stream that ends 50 ms after its one event, by a producer's panic or by its
// return, and leaves as it ends: the client's leaving is read while the connection's strand is
// busy, and is seen on it only after the stream has ended by itself, when what the connection
// waited for last is gone. Gives what went to stderr.
std::string leave_as_the_stream_ends(std::string_view request, bool panics) {
  std::atomic<bool> held = false;
  std::atomic<bool> left = false;
  http::Router router;
  router.add(verb::get, "/slow", [&](http::Request) -> asio::awaitable<http::Response> {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `work`.
    const auto executor = co_await asio::this_coro::executor;
    co_return http::sse_response(executor,
                                 [&, executor](http::SseSink sink) -> asio::awaitable<void> {
                                   sink.send("1");
                                   asio::steady_timer timer(executor, 50ms);
                                   co_await timer.async_wait(asio::use_awaitable);
                                   // The strand's queue: this, the stream's end, then the hold,
                                   // then the connection's wake.
                                   asio::post(executor, [&, executor] {
                                     asio::post(executor, [&] {
                                       held = true;
                                       while (!left) {
                                         std::this_thread::sleep_for(1ms);
                                       }
                                     });
                                   });
                                   if (panics) {
                                     throw std::runtime_error("a producer's panic");
                                   }
                                 });
  });
  std::ostringstream log;
  std::streambuf* const before = std::cerr.rdbuf(log.rdbuf());
  {
    const TestServer server(std::move(router));
    Client client(server.port());
    client.send(request);
    client.read_until("data: 1\n\n");
    while (!held) {
      std::this_thread::sleep_for(1ms);
    }
    client.close();
    // Long enough for the server to read it.
    std::this_thread::sleep_for(50ms);
    left = true;
    std::this_thread::sleep_for(50ms);
  }
  std::cerr.rdbuf(before);
  return log.str();
}

} // namespace

TEST_CASE("disconnect::a client that leaves as a producer throws") {
  CHECK(leave_as_the_stream_ends(kGet, true).contains("a producer's panic"));
}

TEST_CASE("disconnect::a client that leaves as an HTTP/1.0 stream ends") {
  CHECK(leave_as_the_stream_ends("GET /slow HTTP/1.0\r\n\r\n", false).empty());
}

// Once a byte of the next request has come, hyper watches the client no longer: the handler goes on
// to its end.
TEST_CASE("disconnect::a client that leaves after its next request is not seen to go") {
  Seen seen;
  http::Router router;
  router.add(verb::get, "/slow", works(seen, 200ms));
  const TestServer server(std::move(router));
  Client client(server.port());
  client.send(kGet);
  REQUIRE(reaches(seen.started, 1));
  client.send(kGet.substr(0, 3));
  std::this_thread::sleep_for(50ms);
  client.close();
  CHECK(reaches(seen.finished, 1));
}

TEST_CASE("disconnect::a spawned turn goes on without its client") {
  Seen seen;
  http::Router router;
  router.add(verb::get, "/slow", [&seen](http::Request) -> asio::awaitable<http::Response> {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `work`.
    const auto executor = co_await asio::this_coro::executor;
    auto [response, sink] = http::sse_response(executor);
    eros::server::spawn(executor, [](Seen* seen, http::SseSink sink) -> asio::awaitable<void> {
      sink.send("1");
      co_await work(seen, 200ms);
      sink.send("2");
    }(&seen, std::move(sink)));
    co_return std::move(response);
  });
  const TestServer server(std::move(router));
  Client client(server.port());
  client.send(kGet);
  client.read_head();
  REQUIRE(reaches(seen.started, 1));
  client.close();
  CHECK(reaches(seen.finished, 1));
  CHECK(reaches(seen.freed, 1));
}

// An operation that gives its cancellation back as an error, as a store or provider call does.
TEST_CASE("disconnect::an aborted call's error is not acted on") {
  Seen seen;
  std::atomic<int> acted = 0;
  http::Router router;
  router.add(verb::get, "/slow", [&](http::Request) -> asio::awaitable<http::Response> {
    const Slot slot(seen);
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `work`.
    asio::steady_timer timer(co_await asio::this_coro::executor, 5s);
    ++seen.started;
    const auto [error] = co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
    eros::server::throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    ++acted;
    co_return http::text_response(error ? 500 : 200, "");
  });
  const TestServer server(std::move(router));
  Client client(server.port());
  client.send(kGet);
  REQUIRE(reaches(seen.started, 1));
  client.close();
  CHECK(reaches(seen.freed, 1));
  CHECK(acted == 0);
}
