// SPDX-License-Identifier: MIT
#pragma once

// An in-process HTTP server on an ephemeral loopback port, and a raw-socket client that sees the
// exact bytes it writes.

#include "http/router.hpp"
#include "http/server.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/system_error.hpp>

#include <poll.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <regex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace eros::server::testing {

namespace asio = boost::asio;

// The server, its context run by four threads as `serve` runs it on several.
class TestServer {
public:
  explicit TestServer(http::Router router, unsigned threads = 4) {
    start(std::move(router), threads);
  }
  // The server of the router `make` builds on the server's own context, before any thread runs it:
  // a router whose state holds a pool must be built there, as the pool serves only its own context.
  explicit TestServer(const std::function<http::Router(asio::io_context&)>& make,
                      unsigned threads = 4) {
    start(make(io_), threads);
  }
  TestServer(const TestServer&) = delete;
  TestServer& operator=(const TestServer&) = delete;
  TestServer(TestServer&&) = delete;
  TestServer& operator=(TestServer&&) = delete;
  ~TestServer() {
    io_.stop();
    for (std::thread& thread : threads_) {
      thread.join();
    }
  }

  [[nodiscard]] std::uint16_t port() const { return port_; }

private:
  void start(http::Router router, unsigned threads) {
    auto acceptor = http::bind(io_.get_executor(), "127.0.0.1:0");
    if (!acceptor) {
      throw std::runtime_error("bind: " + acceptor.error());
    }
    port_ = acceptor->local_endpoint().port();
    asio::co_spawn(
        io_,
        http::serve(std::move(*acceptor), std::make_shared<const http::Router>(std::move(router))),
        asio::detached);
    // `make` may have run the context to completion, which leaves it stopped.
    io_.restart();
    for (unsigned i = 0; i < threads; ++i) {
      threads_.emplace_back([this] { io_.run(); });
    }
  }

  asio::io_context io_;
  std::vector<std::thread> threads_;
  std::uint16_t port_ = 0;
};

// A blocking client whose reads give up after ten seconds.
class Client {
public:
  explicit Client(std::uint16_t port) : socket_(io_) {
    socket_.connect({asio::ip::make_address("127.0.0.1"), port});
  }

  void send(std::string_view bytes) { asio::write(socket_, asio::buffer(bytes)); }

  // Everything up to and including `delimiter`.
  std::string read_until(std::string_view delimiter) {
    while (!buffered_.contains(delimiter)) {
      if (!fill()) {
        throw std::runtime_error("closed before " + std::string{delimiter});
      }
    }
    const std::size_t end = buffered_.find(delimiter) + delimiter.size();
    std::string out = buffered_.substr(0, end);
    buffered_.erase(0, end);
    return out;
  }

  // A response head, through its blank line.
  std::string read_head() { return read_until("\r\n\r\n"); }

  std::string read(std::size_t count) {
    while (buffered_.size() < count) {
      if (!fill()) {
        throw std::runtime_error("closed early");
      }
    }
    std::string out = buffered_.substr(0, count);
    buffered_.erase(0, count);
    return out;
  }

  // Everything until the server closes the connection.
  std::string read_to_end() {
    while (fill()) {
    }
    return std::exchange(buffered_, {});
  }

  // A chunked body, as written, through its last chunk.
  std::string read_chunked() { return read_until("\r\n0\r\n\r\n"); }

  // Whether the server stays silent, neither writing nor closing, for `wait`.
  [[nodiscard]] bool quiet_for(std::chrono::milliseconds wait) {
    if (!buffered_.empty()) {
      return false;
    }
    pollfd watched{.fd = socket_.native_handle(), .events = POLLIN, .revents = 0};
    return poll(&watched, 1, static_cast<int>(wait.count())) == 0;
  }

  // Ends what the client sends; it still reads.
  void finish() { socket_.shutdown(asio::ip::tcp::socket::shutdown_send); }

  void close() { socket_.close(); }

private:
  // False once the server has closed; a timeout throws.
  bool fill() {
    // A blocking read has no limit of its own: asio waits out a socket's `SO_RCVTIMEO`.
    pollfd watched{.fd = socket_.native_handle(), .events = POLLIN, .revents = 0};
    if (poll(&watched, 1, 10'000) == 0) {
      throw std::runtime_error("nothing read for ten seconds");
    }
    std::array<char, 65536> chunk{};
    boost::system::error_code error;
    const std::size_t count = socket_.read_some(asio::buffer(chunk), error);
    if (error == asio::error::eof || error == asio::error::connection_reset) {
      return false;
    }
    if (error) {
      throw boost::system::system_error(error);
    }
    buffered_.append(chunk.data(), count);
    return true;
  }

  asio::io_context io_;
  asio::ip::tcp::socket socket_;
  std::string buffered_;
};

// The payload of a chunked body: the chunks' data, joined.
inline std::string dechunk(std::string_view raw) {
  std::string out;
  for (;;) {
    const std::size_t line_end = raw.find("\r\n");
    const std::size_t size = std::stoul(std::string{raw.substr(0, line_end)}, nullptr, 16);
    if (size == 0) {
      return out;
    }
    out += raw.substr(line_end + 2, size);
    raw.remove_prefix(line_end + 2 + size + 2);
  }
}

// A response head with its `date` value, which must be an IMF-fixdate, written `<date>`.
inline std::string without_date(const std::string& head) {
  static const std::regex date("\r\ndate: (Mon|Tue|Wed|Thu|Fri|Sat|Sun), [0-9]{2} "
                               "(Jan|Feb|Mar|Apr|May|Jun|Jul|Aug|Sep|Oct|Nov|Dec) [0-9]{4} "
                               "[0-9]{2}:[0-9]{2}:[0-9]{2} GMT\r\n");
  return std::regex_replace(head, date, "\r\ndate: <date>\r\n");
}

} // namespace eros::server::testing
