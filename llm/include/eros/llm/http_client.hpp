// SPDX-License-Identifier: MIT
#pragma once

// The HTTPS client llm sends every provider request through: `reqwest::Client` (0.12.28, upstream's
// feature set) over hyper-util's pooled HTTP/1.1 connections, on Asio coroutines, Beast and
// OpenSSL. It keeps the policies upstream's calls reach: one connect timeout over resolution, TCP,
// proxy CONNECT and the TLS handshake together; idle keep-alive connections pooled per origin and
// dropped after the pool idle timeout; `accept: */*` unless the request names an accept; user
// information in the URL sent as basic authorisation; proxies from the environment and reqwest's
// redirect policy; `text()` as lossy UTF-8 whatever charset the response declares (upstream builds
// reqwest without its `charset` feature).
//
// A connection belongs to the execution context of the coroutine that opened it; that context must
// outlive every copy of the client and every response.

#include "eros/llm/http_error.hpp"
#include "eros/llm/http_types.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/ip/tcp.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace eros::llm::http {

// A request as reqwest's `RequestBuilder` assembles it: the method, the URL text (parsed when it is
// sent), the headers in order and the body.
struct Request {
  std::string method;
  std::string url;
  HeaderMap headers;
  std::string body;
};

// `reqwest::dns::Resolve`: the addresses of a host name. Consulted only for host names: an IP
// literal is connected to directly, as hyper-util does.
class Resolver {
public:
  Resolver() = default;
  Resolver(const Resolver&) = default;
  Resolver(Resolver&&) = default;
  Resolver& operator=(const Resolver&) = default;
  Resolver& operator=(Resolver&&) = default;
  virtual ~Resolver() = default;
  // The error text names why the lookup failed; it reaches no Display.
  virtual boost::asio::awaitable<
      std::expected<std::vector<boost::asio::ip::tcp::endpoint>, std::string>>
  resolve(std::string host, std::uint16_t port) = 0;
};

// `redirect::Policy`: reqwest's default (up to ten) or none.
enum class Redirects : std::uint8_t { Default, None };

// `ClientBuilder`.
struct ClientOptions {
  // `connect_timeout`: none waits as long as the operating system does.
  std::optional<std::chrono::nanoseconds> connect_timeout;
  // `pool_idle_timeout`: an idle pooled connection older than this is not reused.
  std::chrono::nanoseconds pool_idle_timeout = std::chrono::seconds(90);
  // `default_headers`: sent when the request has no value of that name.
  HeaderMap default_headers;
  // The proxies of `ALL_PROXY`, `HTTP_PROXY`, `HTTPS_PROXY` and `NO_PROXY` (or their lower-case
  // names), read when the client is built; `false` is `no_proxy()`.
  bool proxies_from_env = true;
  // A followed redirect keeps the method, headers and body, except that 301 and 302 turn a POST
  // into a bodiless GET and 303 anything but HEAD; a hop to another host or port drops
  // `authorization`, `cookie`, `cookie2`, `proxy-authorization` and `www-authenticate`, and every
  // hop gets the previous URL as `referer` unless it leaves https for http.
  Redirects redirects = Redirects::Default;
  // `https_only(true)`: an `http` URL is a builder error.
  bool https_only = false;
  // `dns_resolver`: none is the system resolver.
  std::shared_ptr<Resolver> resolver;
  // A CA certificate file trusted besides OpenSSL's default verify paths. Set only by tests.
  std::optional<std::filesystem::path> extra_ca_file;
};

namespace detail {
struct ResponseState;
struct ClientState;
} // namespace detail

// `reqwest::Response`. Move-only; destroying it before its body has been read to the end discards
// the connection. A read in flight shares what it reads from: the response may be moved or
// destroyed meanwhile, and the read ends as it would have.
class Response {
public:
  Response(Response&& other) noexcept;
  Response& operator=(Response&& other) noexcept;
  Response(const Response&) = delete;
  Response& operator=(const Response&) = delete;
  ~Response();

  [[nodiscard]] std::uint16_t status() const;
  [[nodiscard]] const HeaderMap& headers() const;
  // `url()`: the URL the response came from, after any redirects, as `url::Url` writes it.
  [[nodiscard]] const std::string& url() const;

  // `text()`: the rest of the body as `String::from_utf8_lossy` decodes it. A failed read is a
  // `Decode` error without a URL.
  boost::asio::awaitable<std::expected<std::string, HttpError>> text();

  // `chunk()`: the next bytes of the body, nothing at its end. A cancelled or failed read is a
  // `Decode` error without a URL and discards the connection; every later call fails the same way.
  // A caller that bounds a read with `cancel_after` on a multi-threaded executor runs it on a
  // strand: Asio's timed cancellation loses its completion when the timer and the read complete
  // on two threads at once.
  boost::asio::awaitable<std::expected<std::optional<std::string>, HttpError>> chunk();

private:
  friend struct detail::ClientState;
  explicit Response(std::unique_ptr<detail::ResponseState> state);

  std::shared_ptr<detail::ResponseState> state_;
};

// `reqwest::Client`. Copies share one connection pool, which is safe to use from many threads. A
// request holds the pool from the call that makes it: the client may go before it is awaited.
class Client {
public:
  // `ClientBuilder::build`: TLS trusts OpenSSL's default verify paths; a host name gets SNI and
  // host-name verification, an IP literal neither (its certificate must name the address).
  explicit Client(ClientOptions options = {});

  // `RequestBuilder::send`: the response once its head has arrived, after any redirects followed.
  // A URL that does not parse is a `Builder` error without a URL; a scheme other than http and
  // https (or http under `https_only`), or a URL `http::Uri` refuses, a `Builder` error with it; a
  // failure to connect a `Request` error with `connect` set (and `timeout` when the connect
  // timeout ran out); any other failure before the head a `Request` error. The URL of an error is
  // the request's, without its user information. Redirects add three: more than ten is a
  // `Redirect` error with the URL that redirected last; a `Location` to a scheme other than http
  // and https a `Builder` error with it; one to http under `https_only` a `Redirect` error with it.
  boost::asio::awaitable<std::expected<Response, HttpError>> send(Request request);

private:
  std::shared_ptr<detail::ClientState> state_;
};

// `tokio::net::lookup_host`, the system resolver a client without a `Resolver` uses: getaddrinfo
// on a thread of its own. The error text is the OS error's.
boost::asio::awaitable<std::expected<std::vector<boost::asio::ip::tcp::endpoint>, std::string>>
lookup_host(std::string host, std::uint16_t port);

} // namespace eros::llm::http
