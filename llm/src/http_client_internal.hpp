// SPDX-License-Identifier: MIT
#pragma once

// The parts of the HTTP client that `http_client.cpp` (sending, reading) and `http_pool.cpp` (the
// connection pool) share.

#include "eros/llm/http_client.hpp"
#include "http_proxy.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/buffer_body.hpp>
#include <boost/beast/http/parser.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace eros::llm::http::detail {

using TlsStream = boost::asio::ssl::stream<boost::asio::ip::tcp::socket&>;

// One HTTP/1.1 connection: plain, TLS, or TLS through a tunnel that is itself TLS (an https
// destination behind an https proxy).
struct Connection {
  explicit Connection(const boost::asio::any_io_executor& executor) : socket(executor) {}

  boost::asio::ip::tcp::socket socket;
  // Set for an https origin or an https proxy; it reads and writes through `socket`.
  std::unique_ptr<TlsStream> tls;
  // Set for an https origin tunnelled through an https proxy; it reads and writes through `tls`.
  std::unique_ptr<boost::asio::ssl::stream<TlsStream&>> tunnel_tls;
  // Bytes read from the connection and not parsed yet.
  boost::beast::flat_buffer buffer;
  // The pool key of the origin: `scheme://authority`.
  std::string key;
  std::chrono::steady_clock::time_point idle_since;
};

// `f` called with the stream the connection's requests go through: the innermost layer.
template <class F> auto with_stream(Connection& connection, F&& f) {
  if (connection.tunnel_tls) {
    return std::forward<F>(f)(*connection.tunnel_tls);
  }
  if (connection.tls) {
    return std::forward<F>(f)(*connection.tls);
  }
  return std::forward<F>(f)(connection.socket);
}

// `percent_encoding::percent_decode`: `%` and two hex digits is a byte, anything else itself.
std::string percent_decode(std::string_view text);

// Standard base64 with padding.
std::string base64(std::string_view bytes);

// reqwest's socket options: no Nagle delay; TCP keep-alive probes after 15 s idle, every 15 s,
// three of them.
void set_socket_options(boost::asio::ip::tcp::socket& socket);

// hyper-util's pool of idle HTTP/1.1 connections, by origin. Thread-safe.
class Pool {
public:
  explicit Pool(std::chrono::nanoseconds idle_timeout) : idle_timeout_(idle_timeout) {}
  Pool(const Pool&) = delete;
  Pool& operator=(const Pool&) = delete;
  Pool(Pool&&) = delete;
  Pool& operator=(Pool&&) = delete;
  // Stops the idle sweep and closes every idle connection.
  ~Pool();

  // The idle connection to `key` used last, or nullptr. A connection idle longer than the timeout,
  // or one the peer has closed or written to while it was idle, is dropped instead.
  std::unique_ptr<Connection> checkout(const std::string& key);

  // Keeps `connection` as idle from now on. The first one starts the idle sweep: hyper-util's
  // `IdleTask`, which every idle timeout (90 ms at least) closes the connections idle longer than
  // the timeout and those the peer has closed, whether or not the pool is used meanwhile. A zero
  // timeout starts none.
  void put(std::unique_ptr<Connection> connection);

private:
  // Moves every expired connection to `dropped`, and with `closed` every one the peer has closed;
  // the caller holds the lock.
  void sweep(std::chrono::steady_clock::time_point now, bool closed,
             std::vector<std::unique_ptr<Connection>>& dropped);

  // The idle sweep, on a thread of its own until the pool goes.
  void sweep_until_stopped();

  std::mutex mutex_;
  std::condition_variable tick_;
  std::chrono::nanoseconds idle_timeout_;
  std::map<std::string, std::vector<std::unique_ptr<Connection>>> idle_;
  bool stopping_ = false;
  std::thread sweeper_;
};

using ResponseParser = boost::beast::http::response_parser<boost::beast::http::buffer_body>;

struct ResponseState {
  std::uint16_t status = 0;
  HeaderMap headers;
  // `url::Url::parse` of the last hop's URI, as reqwest reads tower-http's `RequestUri`.
  std::string url;
  // Until the body has been read to its end or a read failed.
  std::unique_ptr<Connection> connection;
  std::unique_ptr<ResponseParser> parser;
  std::shared_ptr<Pool> pool;
  bool failed = false;
  // Neither the request asked to close the connection nor the response switched protocols.
  bool reusable = true;

  // The body is complete: the connection goes back to the pool when it may be reused.
  void finish();
};

// The endpoints of a host-name lookup, or the text of its error.
using Lookup = std::expected<std::vector<boost::asio::ip::tcp::endpoint>, std::string>;

// `lookup` run on a thread of its own, its answer delivered on `executor`. Until it has been
// delivered the thread holds work on the executor's context, so `run()` does not return while a
// lookup is still going, also one whose caller gave up on it (as tokio waits for its blocking
// threads), and the context outlives the channel the thread delivers through. A context stopped
// and destroyed meanwhile waits in its destructor until the thread is done with it.
boost::asio::awaitable<Lookup> lookup_on_thread(boost::asio::any_io_executor executor,
                                                std::function<Lookup()> lookup);

struct ClientState {
  explicit ClientState(ClientOptions client_options);

  ClientOptions options;
  // `accept: */*`, then the options' default headers.
  HeaderMap default_headers;
  boost::asio::ssl::context tls_context;
  std::shared_ptr<Pool> pool;
  // The proxies from the environment, read when the client was built; none for `no_proxy()`.
  std::optional<ProxyMatcher> proxies;

  static boost::asio::awaitable<std::expected<Response, HttpError>>
  send(std::shared_ptr<ClientState> self, Request request);
};

} // namespace eros::llm::http::detail
