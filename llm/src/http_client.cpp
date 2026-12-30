// SPDX-License-Identifier: MIT
// `reqwest::Client` 0.12.28 with upstream's feature set (rustls, no `charset`), over hyper-util
// 0.1.20's legacy client: one request on one pooled HTTP/1.1 connection, on Asio coroutines.

#include "eros/llm/http_client.hpp"

#include "eros/core/base64.hpp"
#include "eros/core/text.hpp"
#include "http_client_internal.hpp"
#include "http_proxy.hpp"
#include "http_uri.hpp"
#include "url.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/execution/context.hpp>
#include <boost/asio/execution/outstanding_work.hpp>
#include <boost/asio/execution_context.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/prefer.hpp>
#include <boost/asio/query.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/http/error.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/system/error_code.hpp>

#include <openssl/ssl.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace eros::llm::http {

namespace asio = boost::asio;
namespace beast = boost::beast;
using asio::ip::tcp;

namespace detail {

namespace {

// The lookup threads of one execution context still running. The context's shutdown, which its
// destructor runs, waits for them, as tokio's runtime waits for its blocking threads: a thread
// delivers through the context, so the context must outlive it even after `stop()`. Registered
// after the channel service, so that its shutdown comes before that of every service a thread
// touches.
class LookupThreads final : public asio::execution_context::service {
public:
  explicit LookupThreads(asio::execution_context& context) : service(context) {}

  // Every `use_service` of the class finds the one instance of its context through this. Its
  // constructor is empty, but not declared `noexcept`.
  // NOLINTNEXTLINE(bugprone-throwing-static-initialization)
  static inline asio::execution_context::id id;

  void started() {
    const std::scoped_lock lock{mutex_};
    ++running_;
  }

  // The last the thread does with the context: after this, the context may be gone.
  void finished() {
    const std::scoped_lock lock{mutex_};
    --running_;
    done_.notify_all();
  }

private:
  void shutdown() override {
    std::unique_lock lock{mutex_};
    done_.wait(lock, [this] { return running_ == 0; });
  }

  std::mutex mutex_;
  std::condition_variable done_;
  std::size_t running_ = 0;
};

} // namespace

asio::awaitable<Lookup> lookup_on_thread(asio::any_io_executor executor,
                                         std::function<Lookup()> lookup) {
  using Channel = asio::experimental::concurrent_channel<void(boost::system::error_code, Lookup)>;
  auto channel = std::make_shared<Channel>(executor, 1);
  auto& threads = asio::use_service<LookupThreads>(asio::query(executor, asio::execution::context));
  // Counted before the thread exists, so that no shutdown misses it; uncounted if it never does.
  threads.started();
  try {
    std::thread([channel,
                 work = asio::prefer(executor, asio::execution::outstanding_work_t::tracked),
                 lookup = std::move(lookup), &threads] mutable {
      std::ignore = channel->try_send(boost::system::error_code{}, lookup());
      // The lookup may hold what belongs to the context, as the channel and the executor do: let
      // go of all three before the context may stop. Releasing the tracked executor releases the
      // work too, after a strand's own state.
      lookup = nullptr;
      channel = nullptr;
      work = asio::any_io_executor{};
      threads.finished();
    }).detach();
  } catch (...) {
    threads.finished();
    throw;
  }
  auto [error, found] = co_await channel->async_receive(asio::as_tuple(asio::use_awaitable));
  if (error) {
    co_return std::unexpected(error.message());
  }
  co_return std::move(found);
}

namespace {

// hyper's largest response head: its read buffer limit (8 KiB plus 100 headers of 4 KiB).
constexpr std::uint32_t MAX_HEAD_BYTES = 8192 + (4096 * 100);
// The bytes one `chunk()` reads at most.
constexpr std::size_t CHUNK_BYTES = std::size_t{16} * 1024;
// The connect budget when the client has no connect timeout: longer than any connect lasts.
constexpr std::chrono::nanoseconds NO_CONNECT_TIMEOUT = std::chrono::hours(24 * 365 * 100);

// Completions as a tuple holding the error, so that a failed operation does not throw.
auto token() { return asio::as_tuple(asio::use_awaitable); }

int hex_digit(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

std::unexpected<HttpError> builder_error(std::optional<std::string> url) {
  return std::unexpected(HttpError{.kind = HttpError::Kind::Builder, .url = std::move(url)});
}

// `extract_authority` and `basic_auth` of reqwest's `RequestBuilder::new`: a user name or password
// in the URL leaves it and becomes `Basic base64(user:password)`. A user name that does not decode
// to UTF-8 leaves the URL as it is; a password that does not is dropped.
std::optional<std::string> take_basic_auth(llm::detail::CrateUrl& url) {
  const std::string username = percent_decode(url.username());
  if (!core::is_valid_utf8(username)) {
    return std::nullopt;
  }
  std::optional<std::string> password;
  if (const auto encoded = url.password()) {
    std::string decoded = percent_decode(*encoded);
    if (core::is_valid_utf8(decoded)) {
      password = std::move(decoded);
    }
  }
  if (username.empty() && !password) {
    return std::nullopt;
  }
  url.components().set_username("");
  url.components().set_password("");
  return "Basic " +
         core::base64::encode(username + ":" + password.value_or(""), core::base64::STANDARD);
}

// One request as hyper-util's client gets it: from the caller, or from tower-http's redirect layer
// for a hop it follows.
struct Exchange {
  std::string method;
  Uri uri;
  // Without `host`, which each hop adds for its own URI.
  HeaderMap headers;
  std::string body;
};

// Where a URI connects to.
struct Endpoint {
  bool tls = false;
  // A name, or an IP address without brackets.
  std::string host;
  bool host_is_ip = false;
  std::uint16_t port = 0;
};

// hyper-util's `get_host_port`: the host without brackets, the port or the scheme's.
Endpoint endpoint_of(const Uri& uri) {
  Endpoint endpoint;
  endpoint.tls = uri.scheme == "https";
  std::string_view host = uri.host().value_or("");
  if (host.starts_with('[')) {
    host = host.substr(1, host.size() - 2);
  }
  endpoint.host = std::string{host};
  boost::system::error_code not_ip;
  std::ignore = asio::ip::make_address(endpoint.host, not_ip);
  endpoint.host_is_ip = !not_ip;
  endpoint.port = uri.port().value_or(endpoint.tls ? 443 : 80);
  return endpoint;
}

// hyper-util's `set_host`: the host, and the port when it is not the scheme's.
std::string host_header(const Uri& uri) {
  std::string host{uri.host().value_or("")};
  const auto port = uri.port();
  const bool secure = uri.scheme == "https";
  if (port && *port != (secure ? 443 : 80)) {
    const std::string_view authority = uri.authority;
    host += authority.substr(authority.rfind(':'));
  }
  return host;
}

// hyper-util's `origin_form`: the path and query, `/` when there is neither.
std::string origin_form(const Uri& uri) {
  return uri.path_and_query.empty() ? std::string{"/"} : uri.path_and_query;
}

// `GaiResolver`: getaddrinfo on a thread of its own, so that a connect timeout can give up on a
// lookup that is still running.
asio::awaitable<Lookup> system_resolve(asio::any_io_executor executor, std::string host,
                                       std::uint16_t port) {
  return lookup_on_thread(std::move(executor), [host = std::move(host), port] -> Lookup {
    asio::io_context io;
    tcp::resolver resolver{io};
    boost::system::error_code error;
    const auto results = resolver.resolve(host, std::to_string(port), error);
    if (error) {
      return std::unexpected(error.message());
    }
    std::vector<tcp::endpoint> found;
    for (const auto& entry : results) {
      found.push_back(entry.endpoint());
    }
    return found;
  });
}

// How connecting to one group of addresses ended: a socket, or whether the error it reports is a
// timeout.
struct Attempt {
  std::optional<tcp::socket> socket;
  bool timeout = false;
};

bool is_cancelled(const asio::cancellation_state& state) {
  return state.cancelled() != asio::cancellation_type::none;
}

// `ConnectingTcpRemote::connect`: each address in turn, each for `per_address` at most and none
// past `deadline`; when all fail, the first error met. `delay`, when set, is waited out before the
// first address; `on_failure`, when set, is made to expire when every address failed.
asio::awaitable<Attempt> connect_group(std::vector<tcp::endpoint> endpoints,
                                       std::chrono::nanoseconds per_address,
                                       std::chrono::steady_clock::time_point deadline,
                                       asio::steady_timer* delay, asio::steady_timer* on_failure) {
  const auto executor = co_await asio::this_coro::executor;
  const auto cancellation = co_await asio::this_coro::cancellation_state;
  if (delay != nullptr) {
    std::ignore = co_await delay->async_wait(token());
  }
  std::optional<bool> first_timeout;
  for (const auto& endpoint : endpoints) {
    const auto left = deadline - std::chrono::steady_clock::now();
    if (is_cancelled(cancellation) || left <= std::chrono::nanoseconds::zero()) {
      break;
    }
    tcp::socket socket{executor};
    auto [error] = co_await socket.async_connect(
        endpoint, asio::cancel_after(std::min(per_address, left), token()));
    if (!error) {
      co_return Attempt{.socket = std::move(socket), .timeout = false};
    }
    if (!first_timeout) {
      first_timeout = error == asio::error::operation_aborted || error == asio::error::timed_out;
    }
  }
  if (on_failure != nullptr) {
    // Ends a pending wait, and makes a later one return at once.
    std::ignore = on_failure->expires_at(std::chrono::steady_clock::time_point::min());
  }
  co_return Attempt{.socket = std::nullopt, .timeout = first_timeout.value_or(true)};
}

// hyper-util's `ConnectingTcp` with its default happy-eyeballs delay: the addresses of the first
// address's family, and 300 ms later (or as soon as those all failed) the others in parallel; the
// first socket connected wins. Each address gets the budget divided by the size of its group.
// When both groups fail, the error is the one of the group that failed last.
asio::awaitable<Attempt> connect_tcp(std::vector<tcp::endpoint> endpoints,
                                     std::chrono::nanoseconds budget,
                                     std::chrono::steady_clock::time_point deadline) {
  constexpr auto HAPPY_EYEBALLS_DELAY = std::chrono::milliseconds(300);
  const bool v6 = endpoints.front().address().is_v6();
  std::vector<tcp::endpoint> preferred;
  std::vector<tcp::endpoint> fallback;
  for (auto& endpoint : endpoints) {
    (endpoint.address().is_v6() == v6 ? preferred : fallback).push_back(endpoint);
  }
  const auto share = [budget](const std::vector<tcp::endpoint>& group) {
    return budget / static_cast<std::int64_t>(group.size());
  };
  const auto preferred_share = share(preferred);
  if (fallback.empty()) {
    co_return co_await connect_group(std::move(preferred), preferred_share, deadline, nullptr,
                                     nullptr);
  }
  const auto fallback_share = share(fallback);
  const auto executor = co_await asio::this_coro::executor;
  asio::steady_timer delay{executor, HAPPY_EYEBALLS_DELAY};
  auto [order, preferred_thrown, preferred_attempt, fallback_thrown, fallback_attempt] =
      co_await asio::experimental::make_parallel_group(
          asio::co_spawn(
              executor,
              connect_group(std::move(preferred), preferred_share, deadline, nullptr, &delay),
              asio::deferred),
          asio::co_spawn(
              executor,
              connect_group(std::move(fallback), fallback_share, deadline, &delay, nullptr),
              asio::deferred))
          .async_wait(
              [](const std::exception_ptr& thrown, const Attempt& attempt) {
                return !thrown && attempt.socket ? asio::cancellation_type::terminal
                                                 : asio::cancellation_type::none;
              },
              asio::use_awaitable);
  if (preferred_attempt.socket) {
    co_return std::move(preferred_attempt);
  }
  if (fallback_attempt.socket) {
    co_return std::move(fallback_attempt);
  }
  co_return std::move(order[1] == 0 ? preferred_attempt : fallback_attempt);
}

// The host checks of webpki on an OpenSSL connection: subject alternative names only, a wildcard
// only as a whole label; a host name gets SNI, an IP literal none (its certificate must name the
// address). An absolute name (`example.com.`) is sent and checked without its trailing dot, as
// rustls sends it and webpki matches it. `alpn` false clears the context's `http/1.1`, as reqwest's
// TLS config for proxies does.
bool configure_tls(SSL* ssl, const Endpoint& endpoint, bool alpn) {
  SSL_set_hostflags(ssl,
                    X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS | X509_CHECK_FLAG_NEVER_CHECK_SUBJECT);
  if (!alpn && SSL_set_alpn_protos(ssl, nullptr, 0) != 0) {
    return false;
  }
  if (endpoint.host_is_ip) {
    return X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), endpoint.host.c_str()) == 1;
  }
  std::string name = endpoint.host;
  if (name.ends_with('.')) {
    name.pop_back();
  }
  return SSL_set_tlsext_host_name(ssl, name.c_str()) == 1 && SSL_set1_host(ssl, name.c_str()) == 1;
}

// A client handshake on `stream`, given up after `left`.
template <class Stream>
asio::awaitable<bool> handshake(Stream* stream, const Endpoint* endpoint, bool alpn,
                                std::chrono::nanoseconds left) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it.
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage,clang-analyzer-core.NullDereference)
  if (!configure_tls(stream->native_handle(), *endpoint, alpn)) {
    co_return false;
  }
  auto [error] = co_await stream->async_handshake(asio::ssl::stream_base::client,
                                                  asio::cancel_after(left, token()));
  co_return !error;
}

// hyper-util's `tunnel`: `CONNECT` written on `stream`, then the proxy's answer read into 8 KiB at
// most; the tunnel is open once the answer starts with a 200 status line and ends with a blank
// line. Both steps are given up after `left`.
template <class Stream>
asio::awaitable<bool> tunnel(Stream* stream, std::string request, std::chrono::nanoseconds left) {
  const auto deadline = std::chrono::steady_clock::now() + left;
  const auto remaining = [&deadline] { return deadline - std::chrono::steady_clock::now(); };
  auto [write_error, written] =
      co_await asio::async_write(*stream, asio::buffer(request), asio::cancel_after(left, token()));
  if (write_error) {
    co_return false;
  }
  constexpr std::size_t ANSWER_BYTES = 8192;
  std::string answer(ANSWER_BYTES, '\0');
  std::size_t got = 0;
  while (true) {
    auto [read_error, n] =
        co_await stream->async_read_some(asio::buffer(answer.data() + got, answer.size() - got),
                                         asio::cancel_after(remaining(), token()));
    if (read_error || n == 0) {
      co_return false;
    }
    got += n;
    const std::string_view received{answer.data(), got};
    if (!received.starts_with("HTTP/1.1 200") && !received.starts_with("HTTP/1.0 200")) {
      co_return false;
    }
    if (received.ends_with("\r\n\r\n")) {
      co_return true;
    }
    if (got == answer.size()) {
      co_return false;
    }
  }
}

// The headers of reqwest's `Tunnel` after the `Host` line: the proxy's basic authorisation as
// `Proxy-Authorization`; with a default `user-agent`, that first and the authorisation after it as
// `proxy-authorization`.
std::vector<std::pair<std::string, std::string>> connect_headers(const ClientState& state,
                                                                 const Intercept& proxy) {
  std::vector<std::pair<std::string, std::string>> headers;
  const std::string* user_agent = state.default_headers.get("user-agent");
  if (user_agent != nullptr) {
    headers.emplace_back("user-agent", *user_agent);
  }
  if (proxy.basic_auth) {
    headers.emplace_back(user_agent != nullptr ? "proxy-authorization" : "Proxy-Authorization",
                         *proxy.basic_auth);
  }
  return headers;
}

// hyper-util's `HttpConnector` with reqwest's TLS and proxy layers, under one connect timeout:
// resolution (for a host name), TCP, the TLS handshake. Through a proxy, the connection goes to
// the proxy (over TLS for an https one); an https destination then gets a `CONNECT` tunnel and its
// own handshake inside it. An http or https proxy only: reqwest is built without SOCKS.
asio::awaitable<std::expected<std::unique_ptr<Connection>, HttpError>>
connect(std::shared_ptr<ClientState> state, Uri uri, std::optional<Intercept> proxy) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const auto budget =
      std::min(state->options.connect_timeout.value_or(NO_CONNECT_TIMEOUT), NO_CONNECT_TIMEOUT);
  const auto deadline = std::chrono::steady_clock::now() + budget;
  const auto remaining = [&deadline] { return deadline - std::chrono::steady_clock::now(); };
  const auto failed = [&deadline](bool timeout = false,
                                  std::optional<std::string> source = std::nullopt) {
    return std::unexpected(HttpError{
        .kind = HttpError::Kind::Request,
        .timeout = timeout || std::chrono::steady_clock::now() >= deadline,
        .connect = true,
        .source = std::move(source),
    });
  };

  const Endpoint destination = endpoint_of(uri);
  if (proxy && proxy->uri.scheme != "http" && proxy->uri.scheme != "https") {
    co_return failed();
  }
  const Endpoint first = proxy ? endpoint_of(proxy->uri) : destination;

  std::vector<tcp::endpoint> endpoints;
  if (first.host_is_ip) {
    endpoints.emplace_back(asio::ip::make_address(first.host), first.port);
  } else {
    auto lookup = state->options.resolver ? state->options.resolver->resolve(first.host, first.port)
                                          : system_resolve(executor, first.host, first.port);
    auto [thrown, found] = co_await asio::co_spawn(executor, std::move(lookup),
                                                   asio::cancel_after(remaining(), token()));
    if (thrown) {
      co_return failed();
    }
    if (!found) {
      co_return failed(false, std::move(found.error()));
    }
    if (found->empty()) {
      co_return failed();
    }
    endpoints = std::move(*found);
    for (auto& endpoint : endpoints) {
      endpoint.port(first.port);
    }
  }

  auto attempt = co_await connect_tcp(std::move(endpoints), budget, deadline);
  if (!attempt.socket) {
    co_return failed(attempt.timeout);
  }
  auto connection = std::make_unique<Connection>(executor);
  connection->socket = std::move(*attempt.socket);
  set_socket_options(connection->socket);

  const bool tunnelled = proxy && destination.tls;
  if (first.tls) {
    connection->tls = std::make_unique<TlsStream>(connection->socket, state->tls_context);
    if (!co_await handshake(connection->tls.get(), &first, !tunnelled, remaining())) {
      co_return failed();
    }
  }
  if (tunnelled) {
    std::string authority{uri.host().value_or("")};
    authority += ':';
    authority += std::to_string(uri.port().value_or(443));
    std::string request = "CONNECT ";
    request += authority;
    request += " HTTP/1.1\r\nHost: ";
    request += authority;
    request += "\r\n";
    for (const auto& [name, value] : connect_headers(*state, *proxy)) {
      request += name;
      request += ": ";
      request += value;
      request += "\r\n";
    }
    request += "\r\n";
    bool open = false;
    if (connection->tls) {
      open = co_await tunnel(connection->tls.get(), std::move(request), remaining());
    } else {
      open = co_await tunnel(&connection->socket, std::move(request), remaining());
    }
    // rustls takes the server name from `Uri::host`, which keeps an IPv6 address's brackets: no
    // name it accepts.
    if (!open || uri.host().value_or("").starts_with('[')) {
      co_return failed();
    }
    bool shaken = false;
    if (connection->tls) {
      connection->tunnel_tls =
          std::make_unique<asio::ssl::stream<TlsStream&>>(*connection->tls, state->tls_context);
      shaken = co_await handshake(connection->tunnel_tls.get(), &destination, true, remaining());
    } else {
      connection->tls = std::make_unique<TlsStream>(connection->socket, state->tls_context);
      shaken = co_await handshake(connection->tls.get(), &destination, true, remaining());
    }
    if (!shaken) {
      co_return failed();
    }
  }
  connection->key = uri.scheme + "://" + uri.authority;
  co_return connection;
}

char lower_ascii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

// The comma-separated parts of every value of `name`, trimmed; nothing when a value does not read
// as visible ASCII (`HeaderValue::to_str`).
std::optional<std::vector<std::string_view>> tokens_of(const HeaderMap& headers,
                                                       std::string_view name) {
  const auto visible = [](unsigned char c) { return (c >= 32 && c < 127) || c == '\t'; };
  std::vector<std::string_view> tokens;
  for (const auto& [key, value] : headers.entries()) {
    if (key != name) {
      continue;
    }
    if (!std::ranges::all_of(value, visible)) {
      return std::nullopt;
    }
    for (std::size_t start = 0; start <= value.size();) {
      const std::size_t comma = std::min(value.find(',', start), value.size());
      tokens.push_back(core::trim(std::string_view{value}.substr(start, comma - start)));
      start = comma + 1;
    }
  }
  return tokens;
}

// hyper's `content_length_parse_all`: the one number every `content-length` agrees on.
std::optional<std::uint64_t> declared_length(const HeaderMap& headers) {
  std::optional<std::uint64_t> length;
  for (const std::string_view token :
       tokens_of(headers, "content-length").value_or(std::vector<std::string_view>{})) {
    std::uint64_t number = 0;
    const char* const end = std::to_address(token.end());
    const auto [rest, error] = std::from_chars(std::to_address(token.begin()), end, number);
    if (error != std::errc{} || rest != end || (length && *length != number)) {
      return std::nullopt;
    }
    length = number;
  }
  return length;
}

// A request as it goes over the connection.
struct WireRequest {
  std::string bytes;
  // Whether whoever reads the connection finds the end of this request where it is, and takes the
  // connection for no more than this one request's: only then may another request follow.
  bool reusable = false;
};

// Whether a request with these headers leaves its connection fit for another caller's. The headers
// may come from a user, and the pool is everyone's: a request that says anything of its own about
// the connection, or names a host its URI does not, keeps the connection to itself. hyper reads
// only `connection: close` this way.
bool leaves_connection_alone(const HeaderMap& headers, const Uri& uri) {
  constexpr auto ABOUT_THE_CONNECTION = std::to_array<std::string_view>(
      {"connection", "expect", "keep-alive", "proxy-connection", "upgrade"});
  const std::string* host = headers.get("host");
  return host != nullptr && *host == host_header(uri) &&
         std::ranges::none_of(ABOUT_THE_CONNECTION, [&headers](std::string_view name) {
           return headers.get(name) != nullptr;
         });
}

// The request as hyper writes it (`Client::set_length` and its encoder): the framing its headers
// declare, corrected where it can be, and the body in that framing.
//
// - `transfer-encoding`: the body is one chunk, and `chunked` is added when it is not the last
//   coding; a `content-length` that reads as a number goes.
// - A `content-length` that reads as a number stays, and the body is cut to it. One beyond the
//   body's end is sent as it is: the peer may answer without the rest.
// - Any other `content-length`, or none, becomes the body's.
WireRequest wire_request(Exchange exchange, std::string_view target) {
  HeaderMap& headers = exchange.headers;
  std::string& body = exchange.body;
  const auto declared = declared_length(headers);
  // hyper writes a length for a body of known size, and for an empty one of a method that defines
  // a payload.
  const bool payload_method =
      exchange.method == "POST" || exchange.method == "PUT" || exchange.method == "PATCH";
  bool framed = false;
  if (body.empty()) {
    headers.remove("transfer-encoding");
    if (headers.get("content-length") == nullptr && payload_method) {
      headers.insert("content-length", "0");
    }
  } else if (const std::string* coding = headers.get("transfer-encoding")) {
    const auto codings = tokens_of(headers, "transfer-encoding");
    if (!codings ||
        !std::ranges::equal(codings->back(), std::string_view{"chunked"}, {}, lower_ascii)) {
      headers.insert("transfer-encoding", *coding + ", chunked");
    }
    if (declared) {
      headers.remove("content-length");
    }
    body = std::format("{:X}\r\n{}\r\n0\r\n\r\n", body.size(), body);
    // Another coding, or a length beside this one, is not read alike by every server.
    framed =
        *headers.get("transfer-encoding") == "chunked" && headers.get("content-length") == nullptr;
  } else if (declared) {
    body.resize(std::min<std::uint64_t>(body.size(), *declared));
  } else {
    headers.insert("content-length", std::to_string(body.size()));
  }
  if (headers.get("transfer-encoding") == nullptr) {
    const std::string* length = headers.get("content-length");
    framed = length == nullptr ? body.empty() : *length == std::to_string(body.size());
  }

  WireRequest wire{
      .bytes = std::format("{} {} HTTP/1.1\r\n", exchange.method, target),
      .reusable = framed && leaves_connection_alone(headers, exchange.uri),
  };
  for (const auto& [name, value] : headers.entries()) {
    wire.bytes += std::format("{}: {}\r\n", name, value);
  }
  wire.bytes += "\r\n";
  wire.bytes += body;
  return wire;
}

std::unique_ptr<ResponseParser> new_parser(bool head) {
  auto parser = std::make_unique<ResponseParser>();
  parser->body_limit(boost::none);
  parser->header_limit(MAX_HEAD_BYTES);
  parser->skip(head);
  return parser;
}

std::unexpected<HttpError> decode_error() {
  return std::unexpected(HttpError{.kind = HttpError::Kind::Decode});
}

} // namespace

// `percent_encoding::percent_decode`: `%` and two hex digits is a byte, anything else itself.
std::string percent_decode(std::string_view text) {
  std::string bytes;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '%' && i + 2 < text.size() && hex_digit(text[i + 1]) >= 0 &&
        hex_digit(text[i + 2]) >= 0) {
      bytes.push_back(static_cast<char>((hex_digit(text[i + 1]) * 16) + hex_digit(text[i + 2])));
      i += 2;
    } else {
      bytes.push_back(text[i]);
    }
  }
  return bytes;
}

void ResponseState::finish() {
  if (connection && !failed && reusable && parser->keep_alive() && connection->buffer.size() == 0) {
    pool->put(std::move(connection));
  }
  connection.reset();
}

ClientState::ClientState(ClientOptions client_options)
    : options(std::move(client_options)), tls_context(asio::ssl::context::tls_client),
      pool(std::make_shared<Pool>(options.pool_idle_timeout)) {
  default_headers.insert("accept", "*/*");
  for (const auto& [name, value] : options.default_headers.entries()) {
    default_headers.insert(name, value);
  }
  boost::system::error_code no_default_paths;
  std::ignore = tls_context.set_default_verify_paths(no_default_paths);
  if (options.extra_ca_file) {
    tls_context.load_verify_file(options.extra_ca_file->string());
  }
  tls_context.set_verify_mode(asio::ssl::verify_peer);
  SSL_CTX* native = tls_context.native_handle();
  SSL_CTX_set_min_proto_version(native, TLS1_2_VERSION);
  static constexpr std::array<unsigned char, 9> ALPN{8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
  SSL_CTX_set_alpn_protos(native, ALPN.data(), ALPN.size());
  if (options.proxies_from_env) {
    proxies.emplace(ProxyEnv::from_env());
  }
}

namespace {

// One hop through hyper-util's client: a pooled connection to the URI's origin or a new one, the
// request written, the response head read.
asio::awaitable<std::expected<std::unique_ptr<ResponseState>, HttpError>>
send_hop(std::shared_ptr<ClientState> self, Exchange exchange) {
  const auto request_error = [] {
    return std::unexpected(HttpError{.kind = HttpError::Kind::Request});
  };
  std::optional<Intercept> proxy;
  if (self->proxies) {
    proxy = self->proxies->intercept(exchange.uri);
  }
  // hyper-util sends a request to an http destination through a proxy in absolute form.
  std::string target =
      proxy && exchange.uri.scheme == "http" ? to_string(exchange.uri) : origin_form(exchange.uri);
  if (exchange.headers.get("host") == nullptr) {
    exchange.headers.append("host", host_header(exchange.uri));
  }

  auto connection = self->pool->checkout(exchange.uri.scheme + "://" + exchange.uri.authority);
  if (!connection) {
    // On a strand of its own: a timed cancellation (`cancel_after`) is safe only when its timer
    // and the operation it bounds complete on one strand, which a multi-threaded executor does
    // not give.
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto executor = co_await asio::this_coro::executor;
    auto [thrown, made] = co_await asio::co_spawn(asio::make_strand(executor),
                                                  connect(self, exchange.uri, proxy), token());
    if (thrown) {
      std::rethrow_exception(thrown);
    }
    if (!made) {
      co_return std::unexpected(std::move(made.error()));
    }
    connection = std::move(*made);
  }

  const bool head = exchange.method == "HEAD";
  const WireRequest request = wire_request(std::move(exchange), target);
  auto [error, written] = co_await with_stream(*connection, [&request](auto& stream) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.NullDereference)
    return asio::async_write(stream, asio::buffer(request.bytes), token());
  });
  if (error) {
    co_return request_error();
  }

  // An informational head (1xx but 101) is skipped, as hyper does.
  std::unique_ptr<ResponseParser> parser;
  while (true) {
    parser = new_parser(head);
    auto [read_error, read] = co_await with_stream(*connection, [&](auto& stream) {
      return beast::http::async_read_header(stream, connection->buffer, *parser, token());
    });
    if (read_error) {
      co_return request_error();
    }
    const unsigned status = parser->get().result_int();
    if (status < 100 || status >= 200 || status == 101) {
      break;
    }
  }

  auto state = std::make_unique<ResponseState>();
  state->status = static_cast<std::uint16_t>(parser->get().result_int());
  for (const auto& field : parser->get()) {
    state->headers.append(std::string{field.name_string()}, std::string{field.value()});
  }
  state->connection = std::move(connection);
  state->parser = std::move(parser);
  state->pool = self->pool;
  // A 101 switches the connection to another protocol: hyper never pools it. An HTTP/1.0 server
  // may not have read the request's framing.
  state->reusable =
      request.reusable && state->status != 101 && state->parser->get().version() >= 11;
  if (state->parser->is_done()) {
    state->finish();
  }
  co_return state;
}

// `Url::parse` of a URI's Display, as tower-http and reqwest's redirect policy read each hop.
std::optional<llm::detail::CrateUrl> url_of(const Uri& uri) {
  return llm::detail::CrateUrl::parse(to_string(uri));
}

// `Url::port_or_known_default` of an http or https URL.
std::string port_or_default(const llm::detail::CrateUrl& url) {
  const std::string_view port = url.components().get_port();
  if (!port.empty()) {
    return std::string{port};
  }
  return url.components().get_protocol() == "https:" ? "443" : "80";
}

// tower-http's `resolve_uri`: `Location` joined onto the current URI, as a URI.
std::optional<Uri> resolve_location(const HeaderMap& headers, const Uri& base) {
  const std::string* location = headers.get("location");
  if (location == nullptr || !core::is_valid_utf8(*location)) {
    return std::nullopt;
  }
  const auto base_url = url_of(base);
  if (!base_url) {
    return std::nullopt;
  }
  const auto resolved = base_url->join(*location);
  if (!resolved) {
    return std::nullopt;
  }
  return parse_uri(resolved->as_str());
}

// tower-http's `FollowRedirect` method and body rules for `status`: false when it is no redirect.
bool rewrite_for(std::uint16_t status, Exchange& request) {
  const auto drop_payload = [&request] {
    request.body.clear();
    for (const char* name :
         {"content-type", "content-length", "content-encoding", "transfer-encoding"}) {
      request.headers.remove(name);
    }
  };
  constexpr std::uint16_t MOVED_PERMANENTLY = 301;
  constexpr std::uint16_t FOUND = 302;
  constexpr std::uint16_t SEE_OTHER = 303;
  constexpr std::uint16_t TEMPORARY_REDIRECT = 307;
  constexpr std::uint16_t PERMANENT_REDIRECT = 308;
  switch (status) {
  case MOVED_PERMANENTLY:
  case FOUND:
    if (request.method == "POST") {
      request.method = "GET";
      drop_payload();
    }
    return true;
  case SEE_OTHER:
    if (request.method != "HEAD") {
      request.method = "GET";
    }
    drop_payload();
    return true;
  case TEMPORARY_REDIRECT:
  case PERMANENT_REDIRECT:
    return true;
  default:
    return false;
  }
}

// reqwest's `remove_sensitive_headers` and `make_referer` on the headers of a hop to `next` after
// `previous`.
void prepare_hop(HeaderMap& headers, const llm::detail::CrateUrl& next,
                 const llm::detail::CrateUrl& previous) {
  if (next.components().get_hostname() != previous.components().get_hostname() ||
      port_or_default(next) != port_or_default(previous)) {
    for (const char* name :
         {"authorization", "cookie", "cookie2", "proxy-authorization", "www-authenticate"}) {
      headers.remove(name);
    }
  }
  if (next.components().get_protocol() == "http:" &&
      previous.components().get_protocol() == "https:") {
    return;
  }
  auto referer = previous;
  referer.components().set_username("");
  referer.components().set_password("");
  headers.insert("referer", referer.as_str());
}

} // namespace

asio::awaitable<std::expected<Response, HttpError>>
ClientState::send(std::shared_ptr<ClientState> self, Request request) {
  auto url = llm::detail::CrateUrl::parse(request.url);
  if (!url) {
    co_return builder_error(std::nullopt);
  }
  Exchange exchange{
      .method = std::move(request.method),
      .uri = Uri(),
      .headers = HeaderMap(),
      .body = std::move(request.body),
  };
  if (auto authorization = take_basic_auth(*url)) {
    exchange.headers.append("authorization", std::move(*authorization));
  }
  for (const auto& [name, value] : request.headers.entries()) {
    exchange.headers.append(name, value);
  }
  const std::string original = url->as_str();
  const std::string_view scheme = url->components().get_protocol();
  if ((scheme != "http:" && scheme != "https:") ||
      (self->options.https_only && scheme != "https:")) {
    co_return builder_error(original);
  }
  for (const auto& [name, value] : self->default_headers.entries()) {
    if (exchange.headers.get(name) == nullptr) {
      exchange.headers.append(name, value);
    }
  }
  auto uri = parse_uri(original);
  if (!uri) {
    co_return builder_error(original);
  }
  exchange.uri = std::move(*uri);
  // reqwest's `proxy_auth`: an http destination's proxy credentials ride on the request itself,
  // once, unless it names its own.
  if (self->proxies && exchange.uri.scheme == "http" &&
      exchange.headers.get("proxy-authorization") == nullptr) {
    if (const auto proxy = self->proxies->intercept(exchange.uri);
        proxy && proxy->basic_auth &&
        (proxy->uri.scheme == "http" || proxy->uri.scheme == "https")) {
      exchange.headers.append("proxy-authorization", *proxy->basic_auth);
    }
  }

  // tower-http's `FollowRedirect` under reqwest's policy: `exchange` holds the method, URI,
  // headers and body that carry over from hop to hop; each hop sends a copy, with the sensitive
  // headers dropped and a `Referer` set for it alone. An error from a hop names the first URL.
  constexpr std::size_t MAX_REDIRECTS = 10;
  const auto with_url = [&original](HttpError error) {
    if (!error.url) {
      error.url = original;
    }
    return std::unexpected(std::move(error));
  };
  // The response of the hop to `uri`, with its URL; one that does not parse is reqwest's `Decode`
  // error.
  const auto answer = [](std::unique_ptr<ResponseState> state,
                         const Uri& uri) -> std::expected<Response, HttpError> {
    auto url = url_of(uri);
    if (!url) {
      return std::unexpected(HttpError{.kind = HttpError::Kind::Decode});
    }
    state->url = url->as_str();
    return Response{std::move(state)};
  };
  std::vector<llm::detail::CrateUrl> urls;
  Exchange hop = exchange;
  while (true) {
    auto sent = co_await send_hop(self, std::move(hop));
    if (!sent) {
      co_return with_url(std::move(sent.error()));
    }
    if (!rewrite_for((*sent)->status, exchange)) {
      co_return answer(std::move(*sent), exchange.uri);
    }
    auto location = resolve_location((*sent)->headers, exchange.uri);
    if (!location) {
      co_return answer(std::move(*sent), exchange.uri);
    }
    auto previous = url_of(exchange.uri);
    auto next = url_of(*location);
    if (!previous || !next) {
      co_return with_url(HttpError{.kind = HttpError::Kind::Builder});
    }
    urls.push_back(*previous);
    if (self->options.redirects == Redirects::None) {
      co_return answer(std::move(*sent), exchange.uri);
    }
    if (urls.size() > MAX_REDIRECTS) {
      co_return std::unexpected(
          HttpError{.kind = HttpError::Kind::Redirect, .url = previous->as_str()});
    }
    const std::string_view next_scheme = next->components().get_protocol();
    if (next_scheme != "http:" && next_scheme != "https:") {
      co_return builder_error(next->as_str());
    }
    if (self->options.https_only && next_scheme != "https:") {
      co_return std::unexpected(
          HttpError{.kind = HttpError::Kind::Redirect, .url = next->as_str()});
    }
    exchange.uri = std::move(*location);
    hop = exchange;
    prepare_hop(hop.headers, *next, urls.back());
  }
}

} // namespace detail

Response::Response(std::unique_ptr<detail::ResponseState> state) : state_(std::move(state)) {}
Response::Response(Response&& other) noexcept = default;
Response& Response::operator=(Response&& other) noexcept = default;
Response::~Response() = default;

std::uint16_t Response::status() const { return state_->status; }

const HeaderMap& Response::headers() const { return state_->headers; }

const std::string& Response::url() const { return state_->url; }

namespace detail {

namespace {

// `Response::chunk()` on a state the read shares: a response moved or destroyed meanwhile leaves
// the read and what it reads into alive until it ends.
asio::awaitable<std::expected<std::optional<std::string>, HttpError>>
read_chunk(std::shared_ptr<ResponseState> owner) {
  ResponseState& state = *owner;
  if (state.failed) {
    co_return decode_error();
  }
  std::string bytes(CHUNK_BYTES, '\0');
  while (state.connection) {
    if (state.parser->is_done()) {
      state.finish();
      break;
    }
    auto& body = state.parser->get().body();
    body.data = bytes.data();
    body.size = bytes.size();
    body.more = true;
    Connection& connection = *state.connection;
    auto [error, read] = co_await with_stream(connection, [&](auto& stream) {
      return beast::http::async_read_some(stream, connection.buffer, *state.parser, token());
    });
    if (error && error != beast::http::error::need_buffer) {
      state.failed = true;
      state.connection.reset();
      co_return decode_error();
    }
    const std::size_t got = bytes.size() - body.size;
    if (state.parser->is_done()) {
      state.finish();
    }
    if (got > 0) {
      bytes.resize(got);
      co_return std::optional<std::string>{std::move(bytes)};
    }
  }
  co_return std::optional<std::string>{};
}

asio::awaitable<std::expected<std::string, HttpError>>
read_text(std::shared_ptr<ResponseState> owner) {
  std::string body;
  while (true) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    auto next = co_await read_chunk(owner);
    if (!next) {
      co_return std::unexpected(next.error());
    }
    if (!next->has_value()) {
      break;
    }
    body += next->value();
  }
  co_return core::from_utf8_lossy(body);
}

} // namespace

} // namespace detail

asio::awaitable<std::expected<std::optional<std::string>, HttpError>> Response::chunk() {
  return detail::read_chunk(state_);
}

asio::awaitable<std::expected<std::string, HttpError>> Response::text() {
  return detail::read_text(state_);
}

Client::Client(ClientOptions options)
    : state_(std::make_shared<detail::ClientState>(std::move(options))) {}

asio::awaitable<std::expected<Response, HttpError>> Client::send(Request request) {
  return detail::ClientState::send(state_, std::move(request));
}

asio::awaitable<std::expected<std::vector<tcp::endpoint>, std::string>>
lookup_host(std::string host, std::uint16_t port) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  co_return co_await detail::system_resolve(executor, std::move(host), port);
}

} // namespace eros::llm::http
