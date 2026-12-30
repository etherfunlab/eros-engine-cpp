// SPDX-License-Identifier: MIT
#include "http/server.hpp"

#include "cancelled.hpp"
#include "http/body.hpp"
#include "http/head.hpp"
#include "http/rejection.hpp"
#include "http/sse.hpp"
#include "log.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/socket_base.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/string.hpp>
#include <boost/beast/http/empty_body.hpp>
#include <boost/beast/http/error.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/parser.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/system/error_code.hpp>

#include <netdb.h>
#include <sys/socket.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <expected>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace eros::server::http {

namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace bhttp = boost::beast::http;
using asio::ip::tcp;
using boost::system::error_code;

auto token() { return asio::as_tuple(asio::use_awaitable); }

// The most one read of a head takes.
constexpr std::size_t kHeadRead = 65536;

// mio's backlog.
constexpr int kBacklog = 1024;

// An operating-system error as Rust's `io::Error` writes it.
std::string os_error_text(int code) {
  return std::format("{} (os error {})", std::generic_category().message(code), code);
}

// `u16::from_str`: decimal digits after an optional `+`.
std::optional<std::uint16_t> parse_port(std::string_view text) {
  if (text.starts_with('+')) {
    text.remove_prefix(1);
  }
  if (text.empty()) {
    return std::nullopt;
  }
  unsigned value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') {
      return std::nullopt;
    }
    value = (value * 10) + static_cast<unsigned>(c - '0');
    if (value > UINT16_MAX) {
      return std::nullopt;
    }
  }
  return static_cast<std::uint16_t>(value);
}

// The addresses `ToSocketAddrs` gives for `address`: `SocketAddr::from_str` first (`v4:port`,
// `[v6]:port`), else `host:port` split at the last colon, the host an IP address or else looked up.
std::expected<std::vector<tcp::endpoint>, std::string> socket_addresses(std::string_view address) {
  const std::size_t colon = address.rfind(':');
  if (colon == std::string_view::npos) {
    return std::unexpected{std::string{"invalid socket address"}};
  }
  std::string_view host = address.substr(0, colon);
  const auto port = parse_port(address.substr(colon + 1));
  if (!port) {
    return std::unexpected{std::string{"invalid port value"}};
  }
  error_code error;
  if (host.size() >= 2 && host.starts_with('[') && host.ends_with(']')) {
    const auto v6 = asio::ip::make_address_v6(host.substr(1, host.size() - 2), error);
    if (!error) {
      return std::vector<tcp::endpoint>{{v6, *port}};
    }
  }
  const auto ip = asio::ip::make_address(host, error);
  if (!error) {
    return std::vector<tcp::endpoint>{{ip, *port}};
  }

  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* found = nullptr;
  const std::string name{host};
  const int code = getaddrinfo(name.c_str(), nullptr, &hints, &found);
  if (code == EAI_SYSTEM) {
    return std::unexpected{os_error_text(errno)};
  }
  if (code != 0) {
    return std::unexpected{
        std::format("failed to lookup address information: {}", gai_strerror(code))};
  }
  std::vector<tcp::endpoint> endpoints;
  for (const addrinfo* entry = found; entry != nullptr; entry = entry->ai_next) {
    tcp::endpoint endpoint;
    endpoint.resize(entry->ai_addrlen);
    std::memcpy(endpoint.data(), entry->ai_addr, entry->ai_addrlen);
    endpoint.port(*port);
    endpoints.push_back(endpoint);
  }
  freeaddrinfo(found);
  return endpoints;
}

// hyper's `date` value: an IMF-fixdate of the current second.
std::string http_date() {
  const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
  return std::format("{:%a, %d %b %Y %H:%M:%S} GMT", now);
}

// The `http` crate's `canonical_reason`, or `unnamed` for a code it does not name.
std::string_view reason_of(unsigned status, std::string_view unnamed) {
  const std::string_view reason = bhttp::obsolete_reason(static_cast<bhttp::status>(status));
  return reason == "<unknown-status>" ? unnamed : reason;
}

// The status line hyper writes.
std::string status_line(unsigned version, unsigned status) {
  return std::format("HTTP/1.{} {} {}\r\n", version == 10 ? 0 : 1, status,
                     reason_of(status, "<none>"));
}

// tower-http's `DefaultOnFailure`, which `TraceLayer` calls for a 5xx: `latency` runs from the
// request to its response's head.
void log_failure(unsigned status, std::chrono::steady_clock::duration latency) {
  log::error("tower_http::trace::on_failure",
             std::format("response failed classification=Status code: {} {} latency={} ms", status,
                         reason_of(status, "<unknown status code>"),
                         std::chrono::duration_cast<std::chrono::milliseconds>(latency).count()));
}

// The target's path: hyper's `Uri::path`, the origin form without its query, or the path of an
// absolute form.
std::string_view path_of(std::string_view target) {
  if (!target.starts_with('/')) {
    const std::size_t scheme = target.find("://");
    if (scheme == std::string_view::npos) {
      return target;
    }
    target.remove_prefix(scheme + 3);
    const std::size_t start = target.find_first_of("/?");
    if (start == std::string_view::npos || target[start] == '?') {
      return "/";
    }
    target.remove_prefix(start);
  }
  return target.substr(0, target.find('?'));
}

// One chunk, as hyper frames a body of unknown length; the data alone when the body is delimited by
// the connection's end.
std::string framed(std::string_view data, bool chunked) {
  if (!chunked) {
    return std::string{data};
  }
  return std::format("{:X}\r\n{}\r\n", data.size(), data);
}

using Parser = bhttp::request_parser<bhttp::empty_body>;

// One connection: its socket, what has been read off it and not yet parsed, and the request at
// hand, whose `read_body` reads through it.
struct Connection {
  explicit Connection(tcp::socket socket)
      : socket(std::move(socket)),
        watch_ended(this->socket.get_executor(), std::chrono::steady_clock::time_point::max()) {}

  tcp::socket socket;
  beast::flat_buffer buffer;
  // The request's head.
  std::unique_ptr<Parser> parser;
  // Its body, and what is taken of it so far.
  BodyDecoder decoder;
  std::string body;
  // The request's `read_body` was called.
  bool body_taken = false;
  // Its body could not be read; the connection reads nothing more.
  bool read_failed = false;
  // A read is out that watches for the client's leaving; no other may start until it is back.
  bool watching = false;
  // Never due; cancelled when that read is back.
  asio::steady_timer watch_ended;
  // The client has gone.
  bool gone = false;
  // Emitted then: cancels `answer`. Nothing else may be bound to it: the slot keeps what it was
  // last bound to after that has completed, while a coroutine clears its own slot after each
  // operation.
  asio::cancellation_signal on_gone;
  // The stream of the response at hand.
  std::shared_ptr<detail::SseChannel> stream;
};

void client_gone(Connection& connection) {
  connection.gone = true;
  connection.on_gone.emit(asio::cancellation_type::terminal);
}

// hyper's `mid_message_detect_eof`: while the request is answered, one read that ends when the
// client goes. Where it brings bytes instead, those of a next request, they wait in the buffer, and
// the client is watched no longer. A request whose body has not all been read is not watched.
void watch(const std::shared_ptr<Connection>& connection) {
  // hyper's initial read buffer.
  constexpr std::size_t kWatchRead = 8192;
  if (connection->watching || connection->gone || connection->read_failed ||
      !connection->decoder.done() || connection->buffer.size() != 0) {
    return;
  }
  // What has already come is seen before the handler starts.
  error_code error;
  connection->buffer.commit(
      connection->socket.read_some(connection->buffer.prepare(kWatchRead), error));
  if (error != asio::error::would_block) {
    if (error) {
      client_gone(*connection);
    }
    return;
  }
  connection->watching = true;
  connection->socket.async_read_some(connection->buffer.prepare(kWatchRead),
                                     [connection](const error_code& failed, std::size_t read) {
                                       connection->watching = false;
                                       connection->buffer.commit(read);
                                       // The connection's own closing is no news to it.
                                       if (failed && failed != asio::error::operation_aborted) {
                                         client_gone(*connection);
                                       }
                                       connection->watch_ended.cancel();
                                     });
}

// What has been read and not yet parsed.
std::string_view unparsed(const Connection& connection) {
  const auto read = connection.buffer.data();
  return {static_cast<const char*>(read.data()), read.size()};
}

// Decodes what has been read of the body; marks the read failed on one that is not well framed.
void decode_buffered(Connection& connection) {
  if (connection.read_failed) {
    return;
  }
  const auto used = connection.decoder.decode(unparsed(connection), connection.body);
  connection.read_failed = !used;
  connection.buffer.consume(used.value_or(0));
}

// Takes of the body, without waiting, all that has been read of it, else all that one read of what
// has arrived brings, no larger than hyper's read buffer. hyper's `poll_read_body` stops after one
// chunk of a body in chunks.
void take_frame(Connection& connection) {
  if (connection.read_failed || connection.decoder.done()) {
    return;
  }
  if (connection.buffer.size() == 0) {
    error_code error;
    const std::size_t available = connection.socket.available(error);
    if (error || available == 0) {
      return;
    }
    const std::size_t read = connection.socket.read_some(
        connection.buffer.prepare(std::min(available, kHeadLimit)), error);
    if (error) {
      return;
    }
    connection.buffer.commit(read);
  }
  decode_buffered(connection);
}

// hyper's `poll_drain_or_close_read` once the handler is done with the request: whether the body,
// as far as it was left unread, ends with one more `take_frame`, so that the connection can be
// reused. hyper, which stops after one chunk, gives up on a body that has a chunk left.
bool drained(Connection& connection) {
  take_frame(connection);
  return !connection.read_failed && connection.decoder.done();
}

bool expects_continue(const bhttp::request_header<>& head) {
  return head.version() == 11 &&
         beast::iequals(head[bhttp::field::expect], std::string_view{"100-continue"});
}

// `Bytes::from_request` over `Limited`: `Request::read_body`. Each read is at most hyper's read
// buffer, and the limit is checked after each, so the read that takes the body over it may also
// bring the body's end.
asio::awaitable<std::expected<std::string, Rejection>>
read_body(std::shared_ptr<Connection> connection) {
  if (std::exchange(connection->body_taken, true)) {
    co_return std::string{};
  }
  // hyper writes `100 Continue` as the body is first polled.
  if (!connection->decoder.done() && expects_continue(connection->parser->get())) {
    std::ignore = co_await asio::async_write(
        connection->socket, asio::buffer(std::string_view{"HTTP/1.1 100 Continue\r\n\r\n"}),
        token());
  }
  std::string& body = connection->body;
  for (;;) {
    decode_buffered(*connection);
    if (connection->read_failed || connection->decoder.done() || body.size() > kBodyLimit) {
      break;
    }
    const auto [error, read] = co_await connection->socket.async_read_some(
        connection->buffer.prepare(kHeadLimit), token());
    if (error) {
      connection->read_failed = true;
      break;
    }
    connection->buffer.commit(read);
  }
  // What is wrong after the body has passed the limit is not seen.
  if (connection->read_failed && body.size() <= kBodyLimit) {
    co_return std::unexpected{body_read_failed()};
  }
  // With the body read, hyper is back to watching the client.
  watch(connection);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (body.size() > kBodyLimit) {
    co_return std::unexpected{payload_too_large()};
  }
  co_return std::move(body);
}

// Writes the events of a stream until it ends: whether the connection can go on. This runs on the
// strand that owns the channel; a sink wakes the wait by cancelling it.
asio::awaitable<bool> write_stream(std::shared_ptr<Connection> connection,
                                   std::shared_ptr<detail::SseChannel> channel, bool chunked) {
  // A request body the handler left has been drained by now, or never will be.
  watch(connection);
  if (connection->gone) {
    co_return false;
  }
  detail::start(channel);
  auto deadline = std::chrono::steady_clock::now() + channel->keep_alive;
  while (!connection->gone) {
    std::string out;
    if (!channel->events.empty()) {
      for (const std::string& event : channel->events) {
        out += framed(event, chunked);
      }
      channel->events.clear();
    } else if (channel->failed) {
      std::rethrow_exception(channel->failed);
    } else if (channel->closed) {
      channel->held.reset();
      break;
    } else {
      channel->wake.expires_at(deadline);
      const auto [woken] = co_await channel->wake.async_wait(token());
      if (woken || !channel->events.empty() || channel->closed) {
        continue;
      }
      out = framed(": ping\n\n", chunked);
    }
    const auto [error, sent] =
        co_await asio::async_write(connection->socket, asio::buffer(out), token());
    if (error) {
      co_return false;
    }
    deadline = std::chrono::steady_clock::now() + channel->keep_alive;
  }
  if (connection->gone) {
    co_return false;
  }
  if (chunked) {
    const auto [error, sent] = co_await asio::async_write(
        connection->socket, asio::buffer(std::string_view{"0\r\n\r\n"}), token());
    if (error) {
      co_return false;
    }
  }
  // Without chunks the body ends with the connection.
  co_return chunked;
}

// Writes the response to the request at hand: whether the connection can go on to another.
asio::awaitable<bool> write_response(std::shared_ptr<Connection> connection, Response response) {
  const auto& request = connection->parser->get();
  const bool keep_alive = request.keep_alive();
  const bool old = request.version() == 10;
  const bool head_only = request.method() == bhttp::verb::head;
  const bool streaming = response.stream != nullptr;
  // hyper leaves the length out of a 204 or a 304, unless the request was a `HEAD`.
  const bool lengthless = (response.status == 204 || response.status == 304) && !head_only;
  if (!streaming && !lengthless && response.find("content-length") == nullptr) {
    response.headers.push_back(
        {.name = "content-length", .value = std::to_string(response.body.size())});
  }

  // hyper: `connection` as `enforce_version` sets it, the framing, then `date`. The head is
  // written while the connection is still busy with this request, so what the body came to does
  // not show in it.
  std::string head = status_line(request.version(), response.status);
  for (const Header& header : response.headers) {
    head += std::format("{}: {}\r\n", header.name, header.value);
  }
  if (old && keep_alive) {
    head += "connection: keep-alive\r\n";
  } else if (!old && !keep_alive) {
    head += "connection: close\r\n";
  }
  const bool chunked = streaming && !head_only && !old;
  if (chunked) {
    head += "transfer-encoding: chunked\r\n";
  }
  head += std::format("date: {}\r\n\r\n", http_date());
  if (!streaming && !head_only) {
    head += response.body;
  }
  const auto [error, written] =
      co_await asio::async_write(connection->socket, asio::buffer(head), token());
  if (error) {
    co_return false;
  }
  bool reusable = keep_alive && drained(*connection);
  if (streaming && !head_only) {
    const bool ended = co_await write_stream(connection, response.stream, chunked);
    reusable = reusable && ended;
  }
  co_return reusable;
}

// Runs the handler and writes its response: whether the connection can go on to another request.
// Cancelled when the client goes.
asio::awaitable<bool> answer(std::shared_ptr<Connection> connection, Router::Match match,
                             Request request) {
  const auto start = std::chrono::steady_clock::now();
  Response response = co_await (*match.handler)(std::move(request));
  connection->stream = response.stream;
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (response.status >= 500 && response.status < 600) {
    log_failure(response.status, std::chrono::steady_clock::now() - start);
  }
  // axum's `RouteFuture`: `allow` on the fallback's answer, then the length of a whole body.
  if (match.allow && response.find("allow") == nullptr) {
    response.headers.push_back({.name = "allow", .value = std::move(*match.allow)});
  }
  co_return co_await write_response(connection, std::move(response));
}

// Reads the head of the next request. The error is the status hyper refuses it with, none when the
// connection has ended.
asio::awaitable<std::expected<void, std::optional<unsigned>>>
next_head(std::shared_ptr<Connection> connection) {
  // The bytes that were not the whole of the head.
  std::size_t seen = 0;
  for (;;) {
    const std::string_view text = unparsed(*connection);
    const auto end = end_of_head(text, seen);
    if (end ? *end > kHeadLimit : text.size() >= kHeadLimit) {
      co_return std::unexpected{431U};
    }
    // Like hyper, what has come first is parsed at once, to refuse what is no request, and after
    // that nothing until the head has ended.
    if (end || (seen == 0 && !text.empty())) {
      const Head head = read_head(text.substr(0, end.value_or(text.size())));
      connection->parser = std::make_unique<Parser>();
      // The size of the head has been checked.
      connection->parser->header_limit(UINT32_MAX);
      error_code error;
      connection->parser->put(asio::buffer(head.text), error);
      if (error && (end || error != bhttp::error::need_more)) {
        co_return std::unexpected{400U};
      }
      if (end) {
        if (head.refusal) {
          co_return std::unexpected{head.refusal};
        }
        if (head.ambiguous) {
          connection->parser->get().keep_alive(false);
        }
        connection->decoder = head.chunked ? BodyDecoder::chunked() : BodyDecoder(head.length);
        connection->buffer.consume(*end);
        co_return std::expected<void, std::optional<unsigned>>{};
      }
    }
    seen = text.size();
    const auto [error, read] =
        co_await connection->socket.async_read_some(connection->buffer.prepare(kHeadRead), token());
    if (error) {
      co_return std::unexpected{std::nullopt};
    }
    connection->buffer.commit(read);
  }
}

// Reads and answers requests on one connection until it ends.
asio::awaitable<void> serve_connection(std::shared_ptr<Connection> connection,
                                       std::shared_ptr<const Router> router) {
  tcp::socket& stream = connection->socket;
  // `watch` and `take_frame` read what is there without waiting for more.
  error_code ignored;
  std::ignore = stream.non_blocking(true, ignored);
  for (;;) {
    // The read that watched the client through the last response is the first of the next request.
    while (connection->watching) {
      co_await connection->watch_ended.async_wait(token());
    }
    if (connection->gone) {
      co_return;
    }
    connection->body_taken = false;
    if (const auto head = co_await next_head(connection); !head) {
      if (const auto status = head.error()) {
        const std::string answer =
            status_line(11, *status) +
            "connection: close\r\ncontent-length: 0\r\ndate: " + http_date() + "\r\n\r\n";
        std::ignore = co_await asio::async_write(stream, asio::buffer(answer), token());
        std::ignore = stream.shutdown(tcp::socket::shutdown_send, ignored);
      }
      co_return;
    }
    const Parser& parser = *connection->parser;
    connection->body.clear();
    // Unless the client waits for `100 Continue`, hyper starts on the body before the handler runs.
    if (!expects_continue(parser.get())) {
      take_frame(*connection);
    }
    watch(connection);
    if (connection->gone) {
      co_return;
    }

    Request request{
        .head = parser.get().base(),
        .params = {},
        .read_body = [connection] { return read_body(connection); },
        .user = std::nullopt,
    };
    Router::Match match = router->find(request.head.method(), path_of(request.head.target()));
    request.params = std::move(match.params);
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto strand = co_await asio::this_coro::executor;
    const auto [thrown, reusable] =
        co_await asio::co_spawn(strand, answer(connection, std::move(match), std::move(request)),
                                asio::bind_cancellation_slot(connection->on_gone.slot(), token()));
    if (const auto channel = std::exchange(connection->stream, nullptr)) {
      detail::abandon(*channel);
    }
    if (thrown && !connection->gone) {
      std::rethrow_exception(thrown);
    }
    if (!reusable) {
      std::ignore = stream.shutdown(tcp::socket::shutdown_send, ignored);
      co_return;
    }
  }
}

// A connection whose handler throws ends without a response, as a panicking task drops its
// connection; the message goes to stderr, as Rust's panic hook writes it.
asio::awaitable<void> connection(tcp::socket socket, std::shared_ptr<const Router> router) {
  const auto connection = std::make_shared<Connection>(std::move(socket));
  std::string message;
  bool panicked = true;
  try {
    co_await serve_connection(connection, std::move(router));
    panicked = false;
  } catch (const std::exception& e) {
    message = e.what();
  } catch (...) {
    message = "Box<dyn Any>";
  }
  if (panicked) {
    std::cerr << std::format("a connection's task panicked:\n{}\n", message) << std::flush;
  }
  // A read that watches the client holds the connection too.
  error_code ignored;
  std::ignore = connection->socket.close(ignored);
}

// `is_connection_error` in axum's `serve`.
bool is_connection_error(const error_code& error) {
  return error == asio::error::connection_refused || error == asio::error::connection_aborted ||
         error == asio::error::connection_reset;
}

} // namespace

std::expected<tcp::acceptor, std::string> bind(const asio::any_io_executor& executor,
                                               std::string_view address) {
  auto endpoints = socket_addresses(address);
  if (!endpoints) {
    return std::unexpected{std::move(endpoints.error())};
  }
  std::optional<std::string> last_error;
  for (const tcp::endpoint& endpoint : *endpoints) {
    tcp::acceptor acceptor(executor);
    error_code error;
    std::ignore = acceptor.open(endpoint.protocol(), error);
    if (!error) {
      std::ignore = acceptor.set_option(asio::socket_base::reuse_address(true), error);
    }
    if (!error) {
      std::ignore = acceptor.bind(endpoint, error);
    }
    if (!error) {
      std::ignore = acceptor.listen(kBacklog, error);
    }
    if (!error) {
      return acceptor;
    }
    last_error = os_error_text(error.value());
  }
  return std::unexpected{last_error.value_or("could not resolve to any address")};
}

asio::awaitable<void> serve(tcp::acceptor acceptor, std::shared_ptr<const Router> router) {
  const asio::any_io_executor executor = acceptor.get_executor();
  asio::steady_timer pause(executor);
  for (;;) {
    const asio::any_io_executor strand = asio::make_strand(executor);
    auto [error, socket] = co_await acceptor.async_accept(strand, token());
    if (error == asio::error::operation_aborted) {
      co_return;
    }
    if (error) {
      if (!is_connection_error(error)) {
        log::error("axum::serve::listener",
                   std::format("accept error: {}", os_error_text(error.value())));
        pause.expires_after(std::chrono::seconds(1));
        co_await pause.async_wait(token());
      }
      continue;
    }
    asio::co_spawn(strand, connection(std::move(socket), router), asio::detached);
  }
}

} // namespace eros::server::http
