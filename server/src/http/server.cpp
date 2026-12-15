// SPDX-License-Identifier: MIT
#include "http/server.hpp"

#include "http/sse.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/socket_base.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/string.hpp>
#include <boost/beast/http/error.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/parser.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/system/error_code.hpp>

#include <netdb.h>
#include <sys/socket.h>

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

// The status line hyper writes: the `http` crate's reason, or `<none>` for a code it does not
// name.
std::string status_line(unsigned version, unsigned status) {
  std::string_view reason = bhttp::obsolete_reason(static_cast<bhttp::status>(status));
  if (reason == "<unknown-status>") {
    reason = "<none>";
  }
  return std::format("HTTP/1.{} {} {}\r\n", version == 10 ? 0 : 1, status, reason);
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

// The automatic response hyper writes for a request it cannot parse, if any.
std::optional<unsigned> parse_error_status(const error_code& error) {
  if (error == bhttp::error::header_limit) {
    return 431;
  }
  if (error.category() != bhttp::make_error_code(bhttp::error::bad_method).category() ||
      error == bhttp::error::end_of_stream || error == bhttp::error::partial_message) {
    return std::nullopt;
  }
  return 400;
}

// One chunk, as hyper frames a body of unknown length; the data alone when the body is delimited by
// the connection's end.
std::string framed(std::string_view data, bool chunked) {
  if (!chunked) {
    return std::string{data};
  }
  return std::format("{:X}\r\n{}\r\n", data.size(), data);
}

// Reads and answers requests on one connection until it ends.
asio::awaitable<void> serve_connection(tcp::socket socket, std::shared_ptr<const Router> router) {
  beast::flat_buffer buffer;
  for (;;) {
    bhttp::request_parser<bhttp::string_body> parser;
    parser.header_limit(kHeadLimit);
    parser.body_limit(kBodyLimit);
    const auto [head_error, head_bytes] =
        co_await bhttp::async_read_header(socket, buffer, parser, token());
    bool over_limit = head_error == bhttp::error::body_limit;
    if (head_error && !over_limit) {
      if (const auto status = parse_error_status(head_error)) {
        const std::string answer =
            status_line(11, *status) +
            "connection: close\r\ncontent-length: 0\r\ndate: " + http_date() + "\r\n\r\n";
        std::ignore = co_await asio::async_write(socket, asio::buffer(answer), token());
        error_code ignored;
        std::ignore = socket.shutdown(tcp::socket::shutdown_send, ignored);
      }
      co_return;
    }
    if (!over_limit && !parser.is_done()) {
      const auto& head = parser.get();
      if (head.version() == 11 &&
          beast::iequals(head[bhttp::field::expect], std::string_view{"100-continue"})) {
        co_await asio::async_write(
            socket, asio::buffer(std::string_view{"HTTP/1.1 100 Continue\r\n\r\n"}), token());
      }
      const auto [body_error, body_bytes] =
          co_await bhttp::async_read(socket, buffer, parser, token());
      over_limit = body_error == bhttp::error::body_limit;
      if (body_error && !over_limit) {
        co_return;
      }
    }

    Request request{.message = parser.release(), .params = {}, .body_over_limit = over_limit};
    const bhttp::verb method = request.message.method();
    const unsigned version = request.message.version();
    // hyper does not reuse a connection whose request body was left unread.
    bool keep_alive = request.message.keep_alive() && !over_limit;
    Router::Match match = router->find(method, path_of(request.message.target()));
    request.params = std::move(match.params);
    Response response = co_await (*match.handler)(std::move(request));

    // axum's `RouteFuture`: `allow` on the fallback's answer, then the length of a whole body.
    if (match.allow && response.find("allow") == nullptr) {
      response.headers.push_back({.name = "allow", .value = std::move(*match.allow)});
    }
    const bool streaming = response.stream != nullptr;
    if (!streaming && response.find("content-length") == nullptr) {
      response.headers.push_back(
          {.name = "content-length", .value = std::to_string(response.body.size())});
    }

    // hyper: `connection` as `enforce_version` sets it, the framing, then `date`.
    std::string head = status_line(version, response.status);
    for (const Header& header : response.headers) {
      head += std::format("{}: {}\r\n", header.name, header.value);
    }
    if (version == 10 && keep_alive) {
      head += "connection: keep-alive\r\n";
    } else if (version != 10 && !keep_alive) {
      head += "connection: close\r\n";
    }
    const bool head_only = method == bhttp::verb::head;
    const bool chunked = streaming && !head_only && version != 10;
    if (chunked) {
      head += "transfer-encoding: chunked\r\n";
    }
    head += std::format("date: {}\r\n\r\n", http_date());
    if (!streaming && !head_only) {
      head += response.body;
    }
    const auto [error, written] = co_await asio::async_write(socket, asio::buffer(head), token());
    if (error) {
      co_return;
    }
    if (streaming && head_only) {
      response.stream->abandoned = true;
    } else if (streaming) {
      // The stream, until it ends or the client goes. This runs on the strand that owns the
      // channel; a sink wakes the wait by cancelling it.
      detail::SseChannel& channel = *response.stream;
      auto deadline = std::chrono::steady_clock::now() + channel.keep_alive;
      for (;;) {
        std::string out;
        if (!channel.events.empty()) {
          for (const std::string& event : channel.events) {
            out += framed(event, chunked);
          }
          channel.events.clear();
        } else if (channel.closed) {
          break;
        } else {
          channel.wake.expires_at(deadline);
          const auto [woken] = co_await channel.wake.async_wait(token());
          if (woken || !channel.events.empty() || channel.closed) {
            continue;
          }
          out = framed(": ping\n\n", chunked);
        }
        const auto [gone, sent] = co_await asio::async_write(socket, asio::buffer(out), token());
        if (gone) {
          channel.abandoned = true;
          channel.events.clear();
          co_return;
        }
        deadline = std::chrono::steady_clock::now() + channel.keep_alive;
      }
      if (chunked) {
        const auto [gone, sent] = co_await asio::async_write(
            socket, asio::buffer(std::string_view{"0\r\n\r\n"}), token());
        if (gone) {
          co_return;
        }
      }
      // Without chunks the body ends with the connection.
      keep_alive = keep_alive && chunked;
    }
    if (!keep_alive) {
      error_code ignored;
      std::ignore = socket.shutdown(tcp::socket::shutdown_send, ignored);
      co_return;
    }
  }
}

// A connection whose handler throws ends without a response, as a panicking task drops its
// connection; the message goes to stderr, as Rust's panic hook writes it.
asio::awaitable<void> connection(tcp::socket socket, std::shared_ptr<const Router> router) {
  std::string message;
  try {
    co_await serve_connection(std::move(socket), std::move(router));
    co_return;
  } catch (const std::exception& e) {
    message = e.what();
  } catch (...) {
    message = "Box<dyn Any>";
  }
  std::cerr << std::format("a connection's task panicked:\n{}\n", message) << std::flush;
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
        pause.expires_after(std::chrono::seconds(1));
        co_await pause.async_wait(token());
      }
      continue;
    }
    asio::co_spawn(strand, connection(std::move(socket), router), asio::detached);
  }
}

} // namespace eros::server::http
