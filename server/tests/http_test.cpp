// SPDX-License-Identifier: MIT
#include "http/rejection.hpp"
#include "http/response.hpp"
#include "http/router.hpp"
#include "http/server.hpp"
#include "support/http_server.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/http/verb.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <format>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace http = eros::server::http;
using boost::beast::http::verb;
using eros::server::testing::Client;
using eros::server::testing::TestServer;
using eros::server::testing::without_date;

// A handler that answers `text` as plain text.
http::Handler says(std::string text) {
  return [text = std::move(text)](http::Request) -> asio::awaitable<http::Response> {
    co_return http::text_response(200, text);
  };
}

// The layer upstream's `require_auth` is to a request without credentials: 401, empty.
asio::awaitable<http::Response> refuse(http::Request /*request*/, http::Handler /*next*/) {
  co_return http::empty_response(401);
}

std::string get(std::string_view target) {
  return std::format("GET {} HTTP/1.1\r\nhost: localhost\r\n\r\n", target);
}

std::string plain_ok(std::size_t length) {
  return std::format("HTTP/1.1 200 OK\r\ncontent-type: text/plain; charset=utf-8\r\n"
                     "content-length: {}\r\ndate: <date>\r\n\r\n",
                     length);
}

} // namespace

// No route matches: 404 with nothing but `content-length: 0` and `date`, whatever the method, and
// no layer runs.
TEST_CASE("http::unknown_path_is_bare_404") {
  http::Router router;
  router.add(verb::get, "/healthz", says("ok"));
  router.add(verb::post, "/comp/chat/{session_id}/message/stream", says("stream"), {refuse});
  const TestServer server(std::move(router));
  Client client(server.port());

  constexpr std::string_view kNotFound =
      "HTTP/1.1 404 Not Found\r\ncontent-length: 0\r\ndate: <date>\r\n\r\n";
  for (const std::string_view request : {
           "GET /nowhere HTTP/1.1\r\nhost: localhost\r\n\r\n",
           "GET /healthz/ HTTP/1.1\r\nhost: localhost\r\n\r\n",
           "POST /comp/chat/x/message HTTP/1.1\r\nhost: localhost\r\ncontent-length: 0\r\n\r\n",
           "POST /comp/chat/ HTTP/1.1\r\nhost: localhost\r\ncontent-length: 0\r\n\r\n",
           "GET /svc/v1/insights HTTP/1.1\r\nhost: localhost\r\n\r\n",
           "OPTIONS * HTTP/1.1\r\nhost: localhost\r\n\r\n",
       }) {
    INFO(request);
    client.send(request);
    CHECK(without_date(client.read_head()) == kNotFound);
  }
  // The query is not part of the path, nor are the scheme and host of an absolute form; a
  // parameter matches any one segment.
  for (const std::string_view target : {"/healthz?x=1", "http://localhost/healthz?x=/y"}) {
    client.send(get(target));
    CHECK(without_date(client.read_head()) == plain_ok(2));
    CHECK(client.read(2) == "ok");
  }
  client.send("POST /comp/chat/%2F/message/stream HTTP/1.1\r\nhost: localhost\r\n\r\n");
  CHECK(without_date(client.read_head()) ==
        "HTTP/1.1 401 Unauthorized\r\ncontent-length: 0\r\ndate: <date>\r\n\r\n");
  // matchit takes an empty segment for a parameter, unless it is the last.
  client.send("POST /comp/chat//message/stream HTTP/1.1\r\nhost: localhost\r\n\r\n");
  CHECK(without_date(client.read_head()) ==
        "HTTP/1.1 401 Unauthorized\r\ncontent-length: 0\r\ndate: <date>\r\n\r\n");
}

// A path that matches with a method it lacks: 405 with `allow`, the path's methods in registration
// order with `HEAD` after `GET`. Behind a layer the fallback is wrapped too, so a refusing layer
// answers, and `allow` still comes with it.
TEST_CASE("http::wrong_method_is_405_with_allow") {
  http::Router router;
  router.add(verb::get, "/a", says("a"));
  router.add(verb::post, "/b", says("b"));
  router.add(verb::post, "/c", says("c-post"));
  router.add(verb::get, "/c", says("c-get"));
  router.add(verb::post, "/d", says("d"), {refuse});
  const TestServer server(std::move(router));
  Client client(server.port());

  const auto exchange = [&](std::string_view method, std::string_view target) {
    client.send(std::format("{} {} HTTP/1.1\r\nhost: localhost\r\n\r\n", method, target));
    return without_date(client.read_head());
  };
  const auto refused = [](std::string_view allow) {
    return std::format("HTTP/1.1 405 Method Not Allowed\r\nallow: {}\r\ncontent-length: 0\r\n"
                       "date: <date>\r\n\r\n",
                       allow);
  };
  CHECK(exchange("DELETE", "/a") == refused("GET,HEAD"));
  CHECK(exchange("OPTIONS", "/a") == refused("GET,HEAD"));
  CHECK(exchange("POST", "/a") == refused("GET,HEAD"));
  CHECK(exchange("GET", "/b") == refused("POST"));
  CHECK(exchange("HEAD", "/b") == refused("POST"));
  CHECK(exchange("PUT", "/c") == refused("POST,GET,HEAD"));
  CHECK(exchange("PATCH", "/c") == refused("POST,GET,HEAD"));
  CHECK(exchange("FROB", "/c") == refused("POST,GET,HEAD"));
  CHECK(exchange("GET", "/d") ==
        "HTTP/1.1 401 Unauthorized\r\nallow: POST\r\ncontent-length: 0\r\ndate: <date>\r\n\r\n");

  // HEAD runs the GET handler: the GET's length, and no body.
  CHECK(exchange("HEAD", "/c") == plain_ok(5));
  CHECK(exchange("GET", "/c") == plain_ok(5));
  CHECK(client.read(5) == "c-get");
  CHECK(exchange("POST", "/c") == plain_ok(6));
  CHECK(client.read(6) == "c-post");

  http::Router twice;
  twice.add(verb::get, "/a", says("a"));
  CHECK_THROWS_AS(twice.add(verb::get, "/a", says("again")), std::logic_error);
}

// One connection answers request after request, pipelined or not, and says nothing of keep-alive;
// it ends after a response when the client asks for that.
TEST_CASE("http::keep_alive_serves_two_requests") {
  http::Router router;
  router.add(verb::get, "/a", says("a"));
  const TestServer server(std::move(router));

  Client client(server.port());
  client.send(get("/a"));
  CHECK(without_date(client.read_head()) == plain_ok(1));
  CHECK(client.read(1) == "a");
  client.send(get("/a"));
  CHECK(without_date(client.read_head()) == plain_ok(1));
  CHECK(client.read(1) == "a");
  client.send(get("/a") + get("/a"));
  for (int i = 0; i < 2; ++i) {
    CHECK(without_date(client.read_head()) == plain_ok(1));
    CHECK(client.read(1) == "a");
  }

  // `Connection: close`: hyper says it closes, and does.
  client.send("GET /a HTTP/1.1\r\nhost: localhost\r\nconnection: close\r\n\r\n");
  CHECK(without_date(client.read_to_end()) ==
        "HTTP/1.1 200 OK\r\ncontent-type: text/plain; charset=utf-8\r\ncontent-length: 1\r\n"
        "connection: close\r\ndate: <date>\r\n\r\na");

  // HTTP/1.0 is answered in kind, and kept open only when asked.
  Client old(server.port());
  old.send("GET /a HTTP/1.0\r\n\r\n");
  CHECK(without_date(old.read_to_end()) ==
        "HTTP/1.0 200 OK\r\ncontent-type: text/plain; charset=utf-8\r\ncontent-length: 1\r\n"
        "date: <date>\r\n\r\na");
  Client kept(server.port());
  kept.send("GET /a HTTP/1.0\r\nconnection: keep-alive\r\n\r\n");
  CHECK(without_date(kept.read_head()) ==
        "HTTP/1.0 200 OK\r\ncontent-type: text/plain; charset=utf-8\r\ncontent-length: 1\r\n"
        "connection: keep-alive\r\ndate: <date>\r\n\r\n");
  CHECK(kept.read(1) == "a");
  kept.send("GET /a HTTP/1.0\r\nconnection: keep-alive\r\n\r\n");
  CHECK(without_date(kept.read_head()).starts_with("HTTP/1.0 200 OK\r\n"));

  // What hyper cannot parse: a bare 400, and the connection ends.
  Client garbled(server.port());
  garbled.send("GET /a HTTP/1.1\r\nbad header\r\n\r\n");
  CHECK(without_date(garbled.read_to_end()) ==
        "HTTP/1.1 400 Bad Request\r\nconnection: close\r\ncontent-length: 0\r\ndate: <date>\r\n"
        "\r\n");
  Client huge(server.port());
  huge.send("GET /a HTTP/1.1\r\nx-big: " + std::string(http::kHeadLimit, 'x') + "\r\n\r\n");
  CHECK(without_date(huge.read_to_end()) ==
        "HTTP/1.1 431 Request Header Fields Too Large\r\nconnection: close\r\ncontent-length: 0\r\n"
        "date: <date>\r\n\r\n");
}

// A handler that throws, before or after it has waited, ends its connection with not one byte
// written, and reports the panic on stderr; the server serves the next connection.
TEST_CASE("http::handler_exception_closes_connection_without_response") {
  http::Router router;
  router.add(verb::get, "/a", says("a"));
  router.add(verb::get, "/now", [](http::Request) -> asio::awaitable<http::Response> {
    throw std::runtime_error("thrown at once");
    co_return http::empty_response(200);
  });
  router.add(verb::get, "/later", [](http::Request) -> asio::awaitable<http::Response> {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto executor = co_await asio::this_coro::executor;
    co_await asio::post(executor, asio::use_awaitable);
    throw std::runtime_error("thrown later");
  });

  std::ostringstream panics;
  std::streambuf* const before = std::cerr.rdbuf(panics.rdbuf());
  {
    const TestServer server(std::move(router));
    for (const std::string_view target : {"/now", "/later"}) {
      Client client(server.port());
      client.send(get(target));
      CHECK(client.read_to_end().empty());
    }
    Client next(server.port());
    next.send(get("/a"));
    CHECK(without_date(next.read_head()) == plain_ok(1));
  }
  std::cerr.rdbuf(before);
  CHECK(panics.str().contains("thrown at once"));
  CHECK(panics.str().contains("thrown later"));
}

// A body over axum's 2 MiB is not read past the limit: the handler sees it marked, its body
// extractor answers 413, and the connection ends. A body of exactly 2 MiB is read whole.
TEST_CASE("http::over_2_mib_body_is_413") {
  http::Router router;
  router.add(verb::post, "/echo", [](http::Request request) -> asio::awaitable<http::Response> {
    if (request.body_over_limit) {
      co_return http::rejection_response(http::payload_too_large());
    }
    co_return http::text_response(200, std::to_string(request.message.body().size()));
  });
  const TestServer server(std::move(router));
  const std::string too_large =
      "HTTP/1.1 413 Payload Too Large\r\ncontent-type: text/plain; charset=utf-8\r\n"
      "content-length: 56\r\nconnection: close\r\ndate: <date>\r\n\r\n"
      "Failed to buffer the request body: length limit exceeded";

  Client exact(server.port());
  exact.send(std::format("POST /echo HTTP/1.1\r\nhost: localhost\r\ncontent-length: {}\r\n\r\n",
                         http::kBodyLimit) +
             std::string(http::kBodyLimit, 'x'));
  CHECK(without_date(exact.read_head()) == plain_ok(7));
  CHECK(exact.read(7) == "2097152");
  exact.send("POST /echo HTTP/1.1\r\nhost: localhost\r\ncontent-length: 2\r\n\r\nxy");
  CHECK(without_date(exact.read_head()) == plain_ok(1));
  CHECK(exact.read(1) == "2");

  // The declared length alone is over.
  Client declared(server.port());
  declared.send(std::format("POST /echo HTTP/1.1\r\nhost: localhost\r\ncontent-length: {}\r\n\r\n",
                            http::kBodyLimit + 1));
  CHECK(without_date(declared.read_to_end()) == too_large);

  // Chunks: the second takes the total over.
  Client chunked(server.port());
  chunked.send("POST /echo HTTP/1.1\r\nhost: localhost\r\ntransfer-encoding: chunked\r\n\r\n"
               "100000\r\n" +
               std::string(std::size_t{1} << 20U, 'x') + "\r\n100001\r\n");
  CHECK(without_date(chunked.read_to_end()) == too_large);

  // `Expect: 100-continue` is answered before the body is read.
  Client expecting(server.port());
  expecting.send("POST /echo HTTP/1.1\r\nhost: localhost\r\ncontent-length: 3\r\nexpect: "
                 "100-continue\r\n\r\n");
  CHECK(expecting.read_head() == "HTTP/1.1 100 Continue\r\n\r\n");
  expecting.send("abc");
  CHECK(without_date(expecting.read_head()) == plain_ok(1));
  CHECK(expecting.read(1) == "3");
}

// `BIND_ADDR` as Rust reads a socket address, and the errors it gives.
TEST_CASE("http::bind_reads_rust_socket_addresses") {
  asio::io_context io;
  const auto bound = http::bind(io.get_executor(), "127.0.0.1:0");
  REQUIRE(bound);
  CHECK(bound->local_endpoint().address().to_string() == "127.0.0.1");
  CHECK(http::bind(io.get_executor(), "localhost:0"));
  CHECK(http::bind(io.get_executor(), "[::1]:0"));
  CHECK(http::bind(io.get_executor(), "8080").error() == "invalid socket address");
  CHECK(http::bind(io.get_executor(), "127.0.0.1:http").error() == "invalid port value");
  CHECK(http::bind(io.get_executor(), "127.0.0.1:65536").error() == "invalid port value");
  const auto port = bound->local_endpoint().port();
  CHECK(http::bind(io.get_executor(), std::format("127.0.0.1:{}", port)).error() ==
        std::format("{} (os error {})", std::generic_category().message(EADDRINUSE), EADDRINUSE));
}

// matchit's order: a literal segment before a parameter, and back to the parameter when the
// literal leads nowhere. Parameters come back as written, percent-encoding and all.
TEST_CASE("http::router_prefers_literals_and_backtracks") {
  http::Router router;
  router.add(verb::get, "/x/start", says("literal"));
  router.add(verb::get, "/x/{id}", says("parameter"));
  router.add(verb::get, "/a/{x}/c", says("a-x-c"));
  router.add(verb::get, "/a/b/d", says("a-b-d"));

  const auto params = [&](std::string_view path) { return router.find(verb::get, path).params; };
  using Params = std::vector<std::pair<std::string, std::string>>;
  CHECK(params("/x/start").empty());
  CHECK(params("/x/startx") == Params{{"id", "startx"}});
  CHECK(params("/x/a%20b") == Params{{"id", "a%20b"}});
  CHECK(params("/a/b/c") == Params{{"x", "b"}});
  CHECK(params("/a/b/d").empty());
  CHECK(router.find(verb::get, "/a/b/d").handler != router.find(verb::get, "/a/b/c").handler);
  CHECK_FALSE(router.find(verb::get, "/x/start").allow);
  CHECK(router.find(verb::post, "/x/start").allow == "GET,HEAD");
}
