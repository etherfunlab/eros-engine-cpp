// SPDX-License-Identifier: MIT
#pragma once

// The parts of the HTTP client that `http_client.cpp` (sending, reading) and `http_pool.cpp` (the
// connection pool) share.

#include "eros/llm/http_client.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/buffer_body.hpp>
#include <boost/beast/http/parser.hpp>

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace eros::llm::http::detail {

// One HTTP/1.1 connection, plain or TLS.
struct Connection {
  explicit Connection(const boost::asio::any_io_executor& executor) : socket(executor) {}

  boost::asio::ip::tcp::socket socket;
  // Set for an https origin; it reads and writes through `socket`.
  std::unique_ptr<boost::asio::ssl::stream<boost::asio::ip::tcp::socket&>> tls;
  // Bytes read from the connection and not parsed yet.
  boost::beast::flat_buffer buffer;
  // The pool key of the origin: `scheme://authority`.
  std::string key;
  std::chrono::steady_clock::time_point idle_since;
};

// reqwest's socket options: no Nagle delay; TCP keep-alive probes after 15 s idle, every 15 s,
// three of them.
void set_socket_options(boost::asio::ip::tcp::socket& socket);

// hyper-util's pool of idle HTTP/1.1 connections, by origin. Thread-safe.
class Pool {
public:
  explicit Pool(std::chrono::nanoseconds idle_timeout) : idle_timeout_(idle_timeout) {}

  // The idle connection to `key` used last, or nullptr. A connection idle longer than the timeout,
  // or one the peer has closed or written to while it was idle, is dropped instead.
  std::unique_ptr<Connection> checkout(const std::string& key);

  // Keeps `connection` as idle from now on.
  void put(std::unique_ptr<Connection> connection);

private:
  // Moves every expired connection to `dropped`; the caller holds the lock.
  void sweep(std::chrono::steady_clock::time_point now,
             std::vector<std::unique_ptr<Connection>>& dropped);

  std::mutex mutex_;
  std::chrono::nanoseconds idle_timeout_;
  std::map<std::string, std::vector<std::unique_ptr<Connection>>> idle_;
};

using ResponseParser = boost::beast::http::response_parser<boost::beast::http::buffer_body>;

struct ResponseState {
  std::uint16_t status = 0;
  HeaderMap headers;
  // Until the body has been read to its end or a read failed.
  std::unique_ptr<Connection> connection;
  std::unique_ptr<ResponseParser> parser;
  std::shared_ptr<Pool> pool;
  bool failed = false;

  // The body is complete: the connection goes back to the pool when it may be reused.
  void finish();
};

struct ClientState {
  explicit ClientState(ClientOptions client_options);

  ClientOptions options;
  // `accept: */*`, then the options' default headers.
  HeaderMap default_headers;
  boost::asio::ssl::context tls_context;
  std::shared_ptr<Pool> pool;

  static boost::asio::awaitable<std::expected<Response, HttpError>>
  send(std::shared_ptr<ClientState> self, Request request);
};

} // namespace eros::llm::http::detail
