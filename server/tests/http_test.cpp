// SPDX-License-Identifier: MIT
#include "http/extract.hpp"
#include "http/rejection.hpp"
#include "http/response.hpp"
#include "http/router.hpp"
#include "http/server.hpp"
#include "log.hpp"
#include "support/http_server.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/verb.hpp>
#include <catch2/catch_test_macros.hpp>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <format>
#include <iostream>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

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

// What a client gets of a request that cannot be parsed, before the connection ends.
constexpr std::string_view kBadRequest =
    "HTTP/1.1 400 Bad Request\r\nconnection: close\r\ncontent-length: 0\r\ndate: <date>\r\n\r\n";

constexpr std::string_view kHeadTooLarge =
    "HTTP/1.1 431 Request Header Fields Too Large\r\nconnection: close\r\ncontent-length: 0\r\n"
    "date: <date>\r\n\r\n";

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
  CHECK(without_date(garbled.read_to_end()) == kBadRequest);
  Client huge(server.port());
  huge.send("GET /a HTTP/1.1\r\nx-big: " + std::string(http::kHeadLimit, 'x') + "\r\n\r\n");
  CHECK(without_date(huge.read_to_end()) == kHeadTooLarge);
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

namespace {

// The body's length, read as axum's `Bytes` extractor reads it, or its rejection.
asio::awaitable<http::Response> body_length(http::Request request) {
  const auto body = co_await request.read_body();
  if (!body) {
    co_return http::rejection_response(body.error());
  }
  co_return http::text_response(200, std::to_string(body->size()));
}

std::string post(std::string_view target, std::size_t length, std::string_view extra = "") {
  return std::format("POST {} HTTP/1.1\r\nhost: localhost\r\ncontent-length: {}\r\n{}\r\n", target,
                     length, extra);
}

constexpr std::string_view kTooLarge =
    "HTTP/1.1 413 Payload Too Large\r\ncontent-type: text/plain; charset=utf-8\r\n"
    "content-length: 56\r\ndate: <date>\r\n\r\n"
    "Failed to buffer the request body: length limit exceeded";

constexpr std::string_view kUnread =
    "HTTP/1.1 400 Bad Request\r\ncontent-type: text/plain; charset=utf-8\r\n"
    "content-length: 71\r\ndate: <date>\r\n\r\n"
    "Failed to buffer the request body: error reading a body from connection";

} // namespace

// `http_body_util::Limited` under axum's 2 MiB: the declared length is not looked at; the body is
// read until more than 2 MiB of it has come, and only then refused. A body of exactly 2 MiB is read
// whole. The refusal says nothing of the connection, which ends when the rest of the body has not
// already arrived; so does the answer of a route that never reads the body.
TEST_CASE("http::over_2_mib_body_is_413") {
  http::Router router;
  router.add(verb::post, "/echo", body_length);
  router.add(verb::post, "/ignore", says("ignored"));
  const TestServer server(std::move(router));

  Client exact(server.port());
  exact.send(post("/echo", http::kBodyLimit) + std::string(http::kBodyLimit, 'x'));
  CHECK(without_date(exact.read_head()) == plain_ok(7));
  CHECK(exact.read(7) == "2097152");
  exact.send(post("/echo", 2) + "xy");
  CHECK(without_date(exact.read_head()) == plain_ok(1));
  CHECK(exact.read(1) == "2");

  Client declared(server.port());
  declared.send(post("/echo", 3 * http::kBodyLimit));
  CHECK(declared.quiet_for(std::chrono::milliseconds(200)));
  declared.send(std::string(http::kBodyLimit, 'x'));
  CHECK(declared.quiet_for(std::chrono::milliseconds(200)));
  declared.send("x");
  CHECK(without_date(declared.read_to_end()) == kTooLarge);

  // Chunks: the last byte of the second takes the total over.
  Client chunked(server.port());
  chunked.send("POST /echo HTTP/1.1\r\nhost: localhost\r\ntransfer-encoding: chunked\r\n\r\n"
               "100000\r\n" +
               std::string(std::size_t{1} << 20U, 'x') + "\r\n100001\r\n" +
               std::string((std::size_t{1} << 20U) + 1, 'x'));
  CHECK(without_date(chunked.read_to_end()) == kTooLarge);

  Client ignoring(server.port());
  ignoring.send(post("/ignore", 3 * http::kBodyLimit) + "abc");
  CHECK(without_date(ignoring.read_to_end()) == plain_ok(7) + "ignored");
}

// hyper drains what a handler left of a body when it has already arrived, and then keeps the
// connection: after a refusal whose last read crossed the limit, and on a route that never reads
// its body.
TEST_CASE("http::over_limit_body_drained_keeps_the_connection") {
  http::Router router;
  router.add(verb::post, "/echo", body_length);
  router.add(verb::post, "/ignore", says("ignored"));
  const TestServer server(std::move(router));

  Client client(server.port());
  client.send(post("/echo", http::kBodyLimit + 1) + std::string(http::kBodyLimit + 1, 'x'));
  CHECK(without_date(client.read_head()) == kTooLarge.substr(0, kTooLarge.find("Failed")));
  CHECK(client.read(56) == kTooLarge.substr(kTooLarge.find("Failed")));
  client.send(post("/echo", 2) + "xy");
  CHECK(without_date(client.read_head()) == plain_ok(1));
  CHECK(client.read(1) == "2");
  client.send(post("/ignore", 3) + "abc");
  CHECK(without_date(client.read_head()) == plain_ok(7));
  CHECK(client.read(7) == "ignored");
  client.send(post("/echo", 1) + "z");
  CHECK(without_date(client.read_head()) == plain_ok(1));
  CHECK(client.read(1) == "1");
}

// `Expect: 100-continue` is answered when a handler starts to read the body, and only then. Where
// none does (no route, a method the path lacks, a layer that refuses first), the answer comes at
// once, and the connection ends without the body.
TEST_CASE("http::continue_only_when_a_handler_reads_the_body") {
  http::Router router;
  router.add(verb::post, "/echo", body_length);
  router.add(verb::post, "/guarded", body_length, {refuse});
  router.add(verb::get, "/a", says("a"));
  const TestServer server(std::move(router));
  constexpr std::string_view kExpect = "expect: 100-continue\r\n";

  Client expecting(server.port());
  expecting.send(post("/echo", 3, kExpect));
  CHECK(expecting.read_head() == "HTTP/1.1 100 Continue\r\n\r\n");
  expecting.send("abc");
  CHECK(without_date(expecting.read_head()) == plain_ok(1));
  CHECK(expecting.read(1) == "3");

  for (const auto& [target, answer] : {
           std::pair{"/nowhere", "HTTP/1.1 404 Not Found\r\ncontent-length: 0\r\n"},
           std::pair{"/a", "HTTP/1.1 405 Method Not Allowed\r\nallow: GET,HEAD\r\n"
                           "content-length: 0\r\n"},
           std::pair{"/guarded", "HTTP/1.1 401 Unauthorized\r\ncontent-length: 0\r\n"},
       }) {
    INFO(target);
    Client client(server.port());
    client.send(post(target, 3, kExpect));
    CHECK(without_date(client.read_to_end()) == std::string{answer} + "date: <date>\r\n\r\n");
  }
}

// A body that ends early: where a handler reads it, axum's 400 for a body it could not buffer, and
// the connection ends; where none does, the route answers as ever, and the connection ends.
TEST_CASE("http::mid_body_eof_is_400_where_the_body_is_read") {
  http::Router router;
  router.add(verb::post, "/echo", body_length);
  router.add(verb::post, "/ignore", says("ignored"));
  const TestServer server(std::move(router));

  Client reading(server.port());
  reading.send(post("/echo", 10) + "abc");
  reading.finish();
  CHECK(without_date(reading.read_to_end()) == kUnread);

  Client ignoring(server.port());
  ignoring.send(post("/ignore", 10) + "abc");
  ignoring.finish();
  CHECK(without_date(ignoring.read_to_end()) == plain_ok(7) + "ignored");
}

// hyper reads trailers and drops them: they are never among the request's headers, however the
// request arrives. The connection goes on after them.
TEST_CASE("http::trailers_are_not_headers") {
  http::Router router;
  router.add(verb::post, "/type", [](http::Request request) -> asio::awaitable<http::Response> {
    const auto body = co_await request.read_body();
    std::string text = body.value_or("unread");
    text += std::format(" {} {}", request.head.count("content-type"), request.head.count("x-more"));
    co_return http::text_response(200, text);
  });
  const TestServer server(std::move(router));
  Client client(server.port());
  for (int i = 0; i < 2; ++i) {
    client.send("POST /type HTTP/1.1\r\nhost: localhost\r\ntransfer-encoding: chunked\r\n\r\n"
                "2\r\n{}\r\n0\r\ncontent-type: application/json\r\nx-more: 1\r\n\r\n");
    CHECK(without_date(client.read_head()) == plain_ok(6));
    CHECK(client.read(6) == "{} 0 0");
  }
}

// A chunk's extensions that go on for ever: refused at 16 KiB, as a body that is not well framed.
// A route that does not read the body answers as ever, and the connection ends.
TEST_CASE("http::endless_chunk_extensions_are_refused") {
  http::Router router;
  router.add(verb::post, "/echo", body_length);
  router.add(verb::post, "/ignore", says("ignored"));
  const TestServer server(std::move(router));
  const auto head = [](std::string_view target) {
    return std::format("POST {} HTTP/1.1\r\nhost: localhost\r\ntransfer-encoding: chunked\r\n\r\n"
                       "2;",
                       target);
  };

  Client reading(server.port());
  reading.send(head("/echo"));
  reading.send(std::string(16383, 'x'));
  CHECK(reading.quiet_for(std::chrono::milliseconds(200)));
  reading.send("x");
  CHECK(without_date(reading.read_to_end()) == kUnread);

  Client ignoring(server.port());
  ignoring.send(head("/ignore") + std::string(16384, 'x'));
  CHECK(without_date(ignoring.read_to_end()) == plain_ok(7) + "ignored");
}

// hyper parses 100 headers.
TEST_CASE("http::over_100_headers_are_431") {
  http::Router router;
  router.add(verb::get, "/a", says("a"));
  const TestServer server(std::move(router));
  const auto request = [](int headers) {
    std::string out = "GET /a HTTP/1.1\r\n";
    for (int i = 0; i < headers; ++i) {
      out += "x-same: 1\r\n";
    }
    return out + "\r\n";
  };

  Client client(server.port());
  client.send(request(100));
  CHECK(without_date(client.read_head()) == plain_ok(1));
  CHECK(client.read(1) == "a");
  client.send(request(101));
  CHECK(without_date(client.read_to_end()) == kHeadTooLarge);
}

// How a head frames the body, as hyper has it: which heads it refuses, with the bare 400 of a
// request it cannot parse and the end of the connection, and what it makes of the others.
TEST_CASE("http::heads_are_framed_as_hyper_frames_them") {
  http::Router router;
  router.add(verb::post, "/echo", body_length);
  const TestServer server(std::move(router));
  const auto request = [](std::string_view headers, std::string_view body) {
    return std::format("POST /echo HTTP/1.1\r\nhost: localhost\r\n{}\r\n{}", headers, body);
  };
  constexpr std::string_view kChunks = "5\r\nhello\r\n0\r\n\r\n";

  for (const std::string_view headers : {
           // The last coding is not `chunked`, nor is one with a parameter.
           "transfer-encoding: chunked;x\r\n",
           "transfer-encoding: chunked x\r\n",
           "transfer-encoding: chunked, gzip\r\n",
           "transfer-encoding: chunked,\r\n",
           "transfer-encoding: \"chunked\"\r\n",
           "transfer-encoding: \xC3\xA9, chunked\r\n",
           "transfer-encoding:\r\n",
           // Of two lines the last counts.
           "transfer-encoding: chunked\r\ntransfer-encoding: gzip\r\n",
           // Folded lines, whatever the header.
           "transfer-encoding:\r\n chunked\r\n",
           "transfer-encoding: gzip,\r\n\tchunked\r\n",
           "content-length:\r\n 5\r\n",
           "content-length: 5\r\nx-folded: a\r\n b\r\n",
           " x-first: a\r\n",
           // What is no header line, though it is one that frames the body.
           "transfer-encoding : chunked\r\n",
           "transfer-encoding\r\n",
           "transfer-encoding: \x01, chunked\r\n",
           // Lengths.
           "content-length: 5, 5\r\n",
           "content-length: +5\r\n",
           "content-length: 0x5\r\n",
           "content-length:\r\n",
           "content-length: 18446744073709551616\r\n",
           "content-length: 5\r\ncontent-length: 6\r\n",
           // A length is looked at until the transfer encoding has come.
           "content-length: x\r\ntransfer-encoding: chunked\r\n",
       }) {
    INFO(headers);
    Client client(server.port());
    client.send(request(headers, kChunks));
    CHECK(without_date(client.read_to_end()) == kBadRequest);
  }
  Client old(server.port());
  old.send("POST /echo HTTP/1.0\r\ntransfer-encoding: chunked\r\n\r\n");
  CHECK(without_date(old.read_to_end()) == kBadRequest);
  Client longest(server.port());
  longest.send(request("content-length: 18446744073709551614\r\n", ""));
  CHECK(without_date(longest.read_to_end()) == kHeadTooLarge);

  // Taken, and the connection goes on.
  Client client(server.port());
  for (const auto& [headers, body] : {
           std::pair{"transfer-encoding: chunked\r\n", kChunks},
           std::pair{"Transfer-Encoding: \tCHUNKED \r\n", kChunks},
           std::pair{"transfer-encoding: gzip,chunked\r\n", kChunks},
           std::pair{"transfer-encoding: chunked;x, chunked\r\n", kChunks},
           std::pair{"transfer-encoding: chunked, chunked\r\n", kChunks},
           std::pair{"transfer-encoding: chunked\r\ntransfer-encoding: chunked\r\n", kChunks},
           std::pair{"transfer-encoding: gzip\r\ntransfer-encoding: chunked\r\n", kChunks},
           std::pair{"content-length: 5 \r\n", std::string_view{"hello"}},
           std::pair{"content-length: 5\r\ncontent-length: 05\r\n", std::string_view{"hello"}},
           std::pair{"content-length: 5\ncontent-type: text/plain\n", std::string_view{"hello"}},
       }) {
    INFO(headers);
    client.send(request(headers, body));
    CHECK(without_date(client.read_head()) == plain_ok(1));
    CHECK(client.read(1) == "5");
  }

  // With both headers the chunks count, and the connection ends; a length after the transfer
  // encoding is not even read.
  for (const std::string_view headers : {
           "transfer-encoding: chunked\r\ncontent-length: 3\r\n",
           "content-length: 3\r\ntransfer-encoding: chunked\r\n",
           "transfer-encoding: chunked\r\ncontent-length: x\r\n",
       }) {
    INFO(headers);
    Client both(server.port());
    both.send(request(headers, kChunks) + request("content-length: 0\r\n", ""));
    CHECK(without_date(both.read_to_end()) ==
          "HTTP/1.1 200 OK\r\ncontent-type: text/plain; charset=utf-8\r\ncontent-length: 1\r\n"
          "connection: close\r\ndate: <date>\r\n\r\n5");
  }
}

// A head that comes in pieces is the same head, wherever it is cut; one whose start is no request
// is refused before it has ended.
TEST_CASE("http::a_head_in_pieces") {
  http::Router router;
  router.add(verb::post, "/echo", body_length);
  const TestServer server(std::move(router));

  Client client(server.port());
  for (const std::string_view piece : {
           "POST /echo HT",
           "TP/1.1\r",
           "\ntransfer-enc",
           "oding: chun",
           "ked\r\n",
           "\r",
           "\n5\r\nhel",
       }) {
    CHECK(client.quiet_for(std::chrono::milliseconds(20)));
    client.send(piece);
  }
  client.send("lo\r\n0\r\n\r\n");
  CHECK(without_date(client.read_head()) == plain_ok(1));
  CHECK(client.read(1) == "5");

  Client garbage(server.port());
  garbage.send("\x16\x03\x01");
  CHECK(without_date(garbage.read_to_end()) == kBadRequest);

  Client gone(server.port());
  gone.send("POST /echo HTTP/1.1\r\nhost: loc");
  gone.finish();
  CHECK(gone.read_to_end().empty());
}

// A 204 has neither body nor `content-length`, and the connection goes on; a `HEAD` it answers does
// have one, as hyper writes the header axum sets.
TEST_CASE("http::a_204_has_no_content_length") {
  const auto done = [](http::Request) -> asio::awaitable<http::Response> {
    co_return http::empty_response(204);
  };
  http::Router router;
  router.add(verb::delete_, "/gone", done);
  router.add(verb::get, "/gone", done);
  router.add(verb::get, "/a", says("a"));
  const TestServer server(std::move(router));
  Client client(server.port());
  const auto ask = [&client](std::string_view method) {
    client.send(std::format("{} /gone HTTP/1.1\r\nhost: localhost\r\n\r\n", method));
    return without_date(client.read_head());
  };

  constexpr std::string_view kNoContent = "HTTP/1.1 204 No Content\r\ndate: <date>\r\n\r\n";
  CHECK(ask("DELETE") == kNoContent);
  CHECK(ask("GET") == kNoContent);
  CHECK(ask("HEAD") == "HTTP/1.1 204 No Content\r\ncontent-length: 0\r\ndate: <date>\r\n\r\n");
  client.send(get("/a"));
  CHECK(without_date(client.read_head()) == plain_ok(1));
  CHECK(client.read(1) == "a");
}

// tower-http's `TraceLayer`: every 5xx is one ERROR line, and nothing below it is logged.
TEST_CASE("http::a_5xx_is_logged") {
  // The log keeps a pointer to its stream until the next `init`.
  static std::ostringstream lines;
  static std::ostringstream after;
  const auto no_variables = [](std::string_view) { return std::optional<std::string>{}; };
  eros::server::log::init(no_variables, lines, std::cerr);
  const auto answers = [](unsigned status) {
    return [status](http::Request) -> asio::awaitable<http::Response> {
      co_return http::empty_response(status);
    };
  };
  http::Router router;
  router.add(verb::get, "/500", answers(500));
  router.add(verb::get, "/503", answers(503));
  router.add(verb::get, "/599", answers(599));
  router.add(verb::get, "/404", answers(404));
  router.add(verb::get, "/200", answers(200));
  const TestServer server(std::move(router));
  Client client(server.port());
  for (const std::string_view path : {"/200", "/404", "/500", "/503", "/599"}) {
    client.send(get(path));
    client.read_head();
  }
  eros::server::log::init(no_variables, after, std::cerr);

  static const std::regex times("(^|\n)[0-9T:.-]+Z|latency=[0-9]+ ms");
  CHECK(std::regex_replace(lines.str(), times, "$1<>") ==
        "<> ERROR tower_http::trace::on_failure: response failed "
        "classification=Status code: 500 Internal Server Error <>\n"
        "<> ERROR tower_http::trace::on_failure: response failed "
        "classification=Status code: 503 Service Unavailable <>\n"
        "<> ERROR tower_http::trace::on_failure: response failed "
        "classification=Status code: 599 <unknown status code> <>\n");
}

// axum's accept loop: an error other than a connection's own is logged, and accepting resumes a
// second later. The connection whose accept failed is the system's to keep or drop: Linux keeps it
// queued, macOS drops it.
TEST_CASE("http::accept_error_is_logged_and_retried") {
#ifdef __SANITIZE_ADDRESS__
  // The undefined-behaviour sanitiser, which the address one comes with here, opens a pipe when it
  // first meets an object's type, and without descriptors reports a sound object.
  SKIP("the sanitisers need the descriptors this test uses up");
#endif
  // The log keeps a pointer to its stream until the next `init`.
  static std::ostringstream lines;
  static std::ostringstream after;
  const auto no_variables = [](std::string_view) { return std::optional<std::string>{}; };
  eros::server::log::init(no_variables, lines, std::cerr);

  http::Router router;
  router.add(verb::get, "/a", says("a"));
  const TestServer server(std::move(router));

  // A socket made before the descriptors run out, connected after: the server's accept finds none.
  const int peer = socket(AF_INET, SOCK_STREAM, 0);
  REQUIRE(peer >= 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(server.port());
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  rlimit limit{};
  REQUIRE(getrlimit(RLIMIT_NOFILE, &limit) == 0);
  rlimit lowered = limit;
  lowered.rlim_cur = std::min<rlim_t>(limit.rlim_cur, 256);
  std::vector<int> held{open("/dev/null", O_RDONLY)};
  REQUIRE(held.front() >= 0);
  REQUIRE(setrlimit(RLIMIT_NOFILE, &lowered) == 0);
  for (int fd = dup(held.front()); fd >= 0; fd = dup(held.front())) {
    held.push_back(fd);
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API takes a sockaddr.
  const int connected = connect(peer, reinterpret_cast<const sockaddr*>(&address), sizeof address);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  for (const int fd : held) {
    close(fd);
  }
  std::ignore = setrlimit(RLIMIT_NOFILE, &limit);
  close(peer);
  REQUIRE(connected == 0);

  const auto start = std::chrono::steady_clock::now();
  Client next(server.port());
  next.send(get("/a"));
  CHECK(without_date(next.read_head()) == plain_ok(1));
  CHECK(std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(500));

  eros::server::log::init(no_variables, after, std::cerr);
  CHECK(lines.str().contains(
      std::format(" ERROR axum::serve::listener: accept error: {} (os error {})\n",
                  std::generic_category().message(EMFILE), EMFILE)));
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

TEST_CASE("http::wants_stream_reads_the_body_flag_or_accept") {
  const auto wants = [](const std::vector<std::string>& accepts, bool body_flag = false) {
    boost::beast::http::request_header<> head;
    for (const std::string& accept : accepts) {
      head.insert(boost::beast::http::field::accept, accept);
    }
    return http::wants_stream(head, body_flag);
  };
  CHECK_FALSE(wants({}));
  CHECK(wants({}, true));
  for (const std::string_view asks : {
           "text/event-stream",
           "TEXT/Event-Stream",
           "application/json, text/event-stream;q=0.9",
           " text/event-stream ; q = 1 ",
           "text/event-stream;q=0, text/event-stream",
           "text/event-stream;level=0",
           "text/event-stream;q",
           "text/event-stream;q=",
           "text/event-stream;q=nan",
           "text/event-stream;q=0x0",
           "text/event-stream;",
       }) {
    INFO(asks);
    CHECK(wants({std::string(asks)}));
  }
  for (const std::string_view refuses : {
           "text/event-stream;q=0",
           "text/event-stream; q=0.0",
           "text/event-stream;v=1;Q=-0",
           "text/event-stream;q=1e-60",
           "*/*",
           "text/*",
           "application/json",
           "",
           ",;,",
           "x;text/event-stream",
           "text/event-stream\xe9",
       }) {
    INFO(refuses);
    CHECK_FALSE(wants({std::string(refuses)}));
  }
  // Every header counts, and the body's `false` does not veto it.
  CHECK(wants({"application/json", "text/event-stream"}));
}
