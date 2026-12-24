// SPDX-License-Identifier: MIT
#include "http/response.hpp"
#include "http/router.hpp"
#include "http/sse.hpp"
#include "support/http_server.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/http/verb.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <format>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace http = eros::server::http;
using boost::beast::http::verb;
using eros::server::testing::Client;
using eros::server::testing::dechunk;
using eros::server::testing::TestServer;
using eros::server::testing::without_date;
using namespace std::chrono_literals;

constexpr std::string_view kStreamRequest =
    "POST /stream HTTP/1.1\r\nhost: localhost\r\ncontent-length: 0\r\n\r\n";

// One step of a scripted stream: wait, then send `json`.
struct Step {
  std::chrono::milliseconds after;
  std::string json;
};

// Sends the steps from a strand of its own, as a detached turn task does, and lets the sink go.
asio::awaitable<void> play(http::SseSink sink, std::vector<Step> steps) {
  asio::steady_timer timer(co_await asio::this_coro::executor);
  for (Step& step : steps) {
    timer.expires_after(step.after);
    co_await timer.async_wait(asio::use_awaitable);
    sink.send(std::move(step.json));
  }
}

// A route that streams `steps` with keep-alive `interval`.
http::Handler streams(std::vector<Step> steps, std::chrono::milliseconds interval) {
  return [steps = std::move(steps), interval](http::Request) -> asio::awaitable<http::Response> {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto executor = co_await asio::this_coro::executor;
    auto [response, sink] = http::sse_response(executor, interval);
    // A strand of its own on the server's context, apart from the connection's.
    auto& io = static_cast<asio::io_context&>(executor.context());
    asio::co_spawn(asio::make_strand(io), play(std::move(sink), steps), asio::detached);
    co_return std::move(response);
  };
}

} // namespace

// Each frame is `data: <json>` and a blank line, in one chunked body that ends when the stream
// does; the connection then serves the next request.
TEST_CASE("sse::frames_are_data_lines_with_blank_line") {
  http::Router router;
  router.add(verb::post, "/stream", [](http::Request) -> asio::awaitable<http::Response> {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto executor = co_await asio::this_coro::executor;
    auto [response, sink] = http::sse_response(executor);
    sink.send(R"({"type":"meta","n":1})");
    sink.send(R"({"type":"delta","text":"a\nb"})");
    sink.close();
    sink.send(R"({"type":"late"})");
    co_return std::move(response);
  });
  router.add(verb::post, "/played",
             streams(
                 {
                     {.after = 0ms, .json = R"({"type":"done"})"},
                     {.after = 20ms, .json = R"({"type":"final"})"},
                 },
                 15s));
  router.add(verb::post, "/silent", streams({}, 15s));
  const TestServer server(std::move(router));
  Client client(server.port());

  client.send(kStreamRequest);
  client.read_head();
  const std::string raw = client.read_chunked();
  CHECK(raw.ends_with("\r\n0\r\n\r\n"));
  CHECK(dechunk(raw) == "data: {\"type\":\"meta\",\"n\":1}\n\ndata: {\"type\":\"delta\",\"text\":"
                        "\"a\\nb\"}\n\n");

  // Frames from another strand; the stream ends when the last sink goes.
  client.send("POST /played HTTP/1.1\r\nhost: localhost\r\ncontent-length: 0\r\n\r\n");
  client.read_head();
  CHECK(dechunk(client.read_chunked()) ==
        "data: {\"type\":\"done\"}\n\ndata: {\"type\":\"final\"}\n\n");
  client.send("POST /silent HTTP/1.1\r\nhost: localhost\r\ncontent-length: 0\r\n\r\n");
  client.read_head();
  CHECK(client.read_until("0\r\n\r\n") == "0\r\n\r\n");
}

// A `: ping` comment after an interval with no frame, the interval counted again from every frame
// and every ping. Upstream's interval is 15 s; the test's is half a second.
TEST_CASE("sse::ping_after_15s_silence_and_reset") {
  CHECK(http::kSseKeepAlive == 15s);
  http::Router router;
  // Without the restart at B and C a ping would fall at 500 ms, before C.
  router.add(verb::post, "/stream",
             streams(
                 {
                     {.after = 0ms, .json = R"("A")"},
                     {.after = 300ms, .json = R"("B")"},
                     {.after = 300ms, .json = R"("C")"},
                     {.after = 750ms, .json = R"("D")"},
                 },
                 500ms));
  const TestServer server(std::move(router));
  Client client(server.port());
  client.send(kStreamRequest);
  client.read_head();
  CHECK(dechunk(client.read_chunked()) ==
        "data: \"A\"\n\ndata: \"B\"\n\ndata: \"C\"\n\n: ping\n\ndata: \"D\"\n\n");
}

// axum's `Sse` headers as upstream's `SseHeadersLayer` leaves them, then hyper's.
TEST_CASE("sse::headers_are_upstreams") {
  http::Router router;
  router.add(verb::post, "/stream", streams({{.after = 0ms, .json = "{}"}}, 15s));
  const TestServer server(std::move(router));
  Client client(server.port());
  client.send(kStreamRequest);
  CHECK(without_date(client.read_head()) ==
        "HTTP/1.1 200 OK\r\ncontent-type: text/event-stream\r\n"
        "cache-control: no-cache, no-transform, private\r\nx-accel-buffering: no\r\n"
        "transfer-encoding: chunked\r\ndate: <date>\r\n\r\n");
  CHECK(client.read_chunked() == "A\r\ndata: {}\n\n\r\n0\r\n\r\n");
}

// A client that leaves mid-stream: the frames still sent are dropped, and the server goes on.
TEST_CASE("sse::frames_after_the_client_left_are_dropped") {
  http::Router router;
  const std::vector<Step> steps(10, {.after = 30ms, .json = R"({"type":"delta"})"});
  router.add(verb::post, "/stream", streams(steps, 15s));
  router.add(verb::get, "/a", [](http::Request) -> asio::awaitable<http::Response> {
    co_return http::text_response(200, "a");
  });
  const TestServer server(std::move(router));
  {
    Client client(server.port());
    client.send(kStreamRequest);
    client.read_head();
    client.read_until("\n\n\r\n");
    client.close();
  }
  std::this_thread::sleep_for(400ms);
  Client next(server.port());
  next.send("GET /a HTTP/1.1\r\nhost: localhost\r\n\r\n");
  CHECK(next.read_head().starts_with("HTTP/1.1 200 OK\r\n"));
}

// A stream's head is written while its request is in hand, so it does not show what becomes of the
// body: one read under `Expect: 100-continue` is answered `100 Continue` first, and the connection
// goes on; one left unread and not yet arrived ends the connection once the stream is done.
TEST_CASE("sse::stream_head_is_the_same_whatever_the_body") {
  http::Router router;
  router.add(verb::post, "/stream", streams({{.after = 0ms, .json = "{}"}}, 15s));
  router.add(verb::post, "/read", [](http::Request request) -> asio::awaitable<http::Response> {
    const auto body = co_await request.read_body();
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `streams`.
    const auto executor = co_await asio::this_coro::executor;
    auto [response, sink] = http::sse_response(executor);
    sink.send(std::format(R"({{"length":{}}})", body.value_or(std::string{}).size()));
    co_return std::move(response);
  });
  const TestServer server(std::move(router));
  constexpr std::string_view kHead =
      "HTTP/1.1 200 OK\r\ncontent-type: text/event-stream\r\n"
      "cache-control: no-cache, no-transform, private\r\nx-accel-buffering: no\r\n"
      "transfer-encoding: chunked\r\ndate: <date>\r\n\r\n";

  Client reading(server.port());
  reading.send("POST /read HTTP/1.1\r\nhost: localhost\r\ncontent-length: 3\r\n"
               "expect: 100-continue\r\n\r\n");
  CHECK(reading.read_head() == "HTTP/1.1 100 Continue\r\n\r\n");
  reading.send("abc");
  CHECK(without_date(reading.read_head()) == kHead);
  CHECK(dechunk(reading.read_chunked()) == "data: {\"length\":3}\n\n");
  reading.send(kStreamRequest);
  CHECK(without_date(reading.read_head()) == kHead);
  CHECK(dechunk(reading.read_chunked()) == "data: {}\n\n");

  Client unread(server.port());
  unread.send("POST /stream HTTP/1.1\r\nhost: localhost\r\ncontent-length: 10\r\n\r\nabc");
  const std::string answer = unread.read_to_end();
  CHECK(without_date(answer.substr(0, answer.find("\r\n\r\n") + 4)) == kHead);
  CHECK(dechunk(answer.substr(answer.find("\r\n\r\n") + 4)) == "data: {}\n\n");
}
