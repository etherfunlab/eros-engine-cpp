// SPDX-License-Identifier: MIT
// `reqwest::Client` 0.12.28 with upstream's feature set (rustls, no `charset`), over hyper-util
// 0.1.20's legacy client: one request on one pooled HTTP/1.1 connection, on Asio coroutines.

#include "eros/llm/http_client.hpp"

#include "eros/core/text.hpp"
#include "http_client_internal.hpp"
#include "url.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/http/error.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/system/error_code.hpp>

#include <openssl/ssl.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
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

// hyper's largest response head: its read buffer limit (8 KiB plus 100 headers of 4 KiB).
constexpr std::uint32_t MAX_HEAD_BYTES = 8192 + (4096 * 100);
// `http::Uri`'s longest text.
constexpr std::size_t MAX_URI_LENGTH = 65534;
// The bytes one `chunk()` reads at most.
constexpr std::size_t CHUNK_BYTES = std::size_t{16} * 1024;
// The connect budget when the client has no connect timeout: longer than any connect lasts.
constexpr std::chrono::nanoseconds NO_CONNECT_TIMEOUT = std::chrono::hours(24 * 365 * 100);

// Completions as a tuple holding the error, so that a failed operation does not throw.
auto token() { return asio::as_tuple(asio::use_awaitable); }

// What `send` needs of a request once its URL has been checked.
struct Target {
  // `Url::as_str` without the user information: the URL of an error.
  std::string url;
  bool tls = false;
  // The host to connect to: a name, or an IP address without brackets.
  std::string host;
  bool host_is_ip = false;
  std::uint16_t port = 0;
  // `scheme://authority`.
  std::string key;
  std::string method;
  // The request target: path and query.
  std::string target;
  // The request's headers after the defaults and `host`, in the order hyper writes them.
  HeaderMap headers;
  std::string body;
};

std::unexpected<HttpError> builder_error(std::optional<std::string> url) {
  return std::unexpected(HttpError{.kind = HttpError::Kind::Builder, .url = std::move(url)});
}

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

// Standard base64 with padding.
std::string base64(std::string_view bytes) {
  constexpr std::string_view ALPHABET =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (std::size_t i = 0; i < bytes.size(); i += 3) {
    const std::size_t n = std::min<std::size_t>(3, bytes.size() - i);
    std::uint32_t group = 0;
    for (std::size_t k = 0; k < 3; ++k) {
      group = (group << 8U) | (k < n ? static_cast<unsigned char>(bytes[i + k]) : 0U);
    }
    for (std::size_t k = 0; k < 4; ++k) {
      out.push_back(k <= n ? ALPHABET[(group >> (18U - (6U * k))) & 0x3FU] : '=');
    }
  }
  return out;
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
  return "Basic " + base64(username + ":" + password.value_or(""));
}

// `http::Uri`'s table of the bytes an authority may hold as they are.
bool is_uri_char(char c) {
  const auto b = static_cast<unsigned char>(c);
  if (b >= 0x80U) {
    return false;
  }
  if ((b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9')) {
    return true;
  }
  return std::string_view{"!#$&'()*+,-./:;=?@[]_~"}.contains(c);
}

// `validate_authority_bytes` of http 1.5.0, over the authority of a URL's serialisation.
bool authority_accepted(std::string_view authority) {
  if (authority.empty()) {
    return false;
  }
  unsigned colons = 0;
  bool start_bracket = false;
  bool end_bracket = false;
  bool has_percent = false;
  std::size_t at_sign = authority.size();
  constexpr unsigned MAX_COLONS = 8;
  for (std::size_t i = 0; i < authority.size(); ++i) {
    const char c = authority[i];
    if (!is_uri_char(c)) {
      if (c != '%') {
        return false;
      }
      has_percent = true;
    } else if (c == ':') {
      if (colons >= MAX_COLONS) {
        return false;
      }
      ++colons;
    } else if (c == '[') {
      if (has_percent || start_bracket) {
        return false;
      }
      start_bracket = true;
    } else if (c == ']') {
      if (!start_bracket || end_bracket) {
        return false;
      }
      end_bracket = true;
      colons = 0;
      has_percent = false;
    } else if (c == '@') {
      at_sign = i;
      colons = 0;
      has_percent = false;
    }
  }
  return start_bracket == end_bracket && colons <= 1 && at_sign + 1 != authority.size() &&
         !has_percent;
}

// Where the authority of an http(s) URL's serialisation starts: after `://`.
std::size_t authority_start(std::string_view href) { return href.find("://") + 3; }

// The authority of an http(s) URL's serialisation: from `://` to the path, query or fragment.
std::string_view authority_of(std::string_view href) {
  const std::size_t start = authority_start(href);
  return href.substr(start, href.find_first_of("/?#", start) - start);
}

// The path and query of an http(s) URL's serialisation, as hyper-util sends them in origin form.
std::string_view origin_form(std::string_view href) {
  std::string_view rest = href.substr(authority_start(href) + authority_of(href).size());
  rest = rest.substr(0, rest.find('#'));
  return rest.empty() ? std::string_view{"/"} : rest;
}

// The steps of reqwest's `RequestBuilder::new` and `execute_request`, and hyper-util's `set_host`,
// that come before any I/O.
std::expected<Target, HttpError> prepare(const ClientState& state, Request request) {
  auto url = llm::detail::CrateUrl::parse(request.url);
  if (!url) {
    return builder_error(std::nullopt);
  }
  Target target;
  if (auto authorization = take_basic_auth(*url)) {
    target.headers.append("authorization", std::move(*authorization));
  }
  for (const auto& [name, value] : request.headers.entries()) {
    target.headers.append(name, value);
  }
  target.url = url->as_str();
  const std::string_view scheme = url->components().get_protocol();
  if ((scheme != "http:" && scheme != "https:") ||
      (state.options.https_only && scheme != "https:")) {
    return builder_error(target.url);
  }
  const std::string_view authority = authority_of(target.url);
  if (target.url.size() > MAX_URI_LENGTH || !authority_accepted(authority)) {
    return builder_error(target.url);
  }
  for (const auto& [name, value] : state.default_headers.entries()) {
    if (target.headers.get(name) == nullptr) {
      target.headers.append(name, value);
    }
  }
  if (target.headers.get("host") == nullptr) {
    target.headers.append("host", std::string{authority});
  }

  target.tls = scheme == "https:";
  std::string_view host = url->components().get_hostname();
  if (host.starts_with('[')) {
    host = host.substr(1, host.size() - 2);
  }
  target.host = std::string{host};
  boost::system::error_code not_ip;
  std::ignore = asio::ip::make_address(target.host, not_ip);
  target.host_is_ip = !not_ip;
  const std::string_view port = url->components().get_port();
  if (!port.empty()) {
    target.port = static_cast<std::uint16_t>(std::stoul(std::string{port}));
  } else {
    target.port = target.tls ? 443 : 80;
  }
  target.key = std::string{scheme} + "//" + std::string{authority};
  target.method = std::move(request.method);
  target.target = std::string{origin_form(target.url)};
  target.body = std::move(request.body);
  return target;
}

// `GaiResolver`: getaddrinfo on a thread of its own, so that a connect timeout can give up on a
// lookup that is still running.
asio::awaitable<std::expected<std::vector<tcp::endpoint>, std::string>>
system_resolve(asio::any_io_executor executor, std::string host, std::uint16_t port) {
  using Channel = asio::experimental::concurrent_channel<void(boost::system::error_code,
                                                              std::vector<tcp::endpoint>)>;
  auto channel = std::make_shared<Channel>(executor, 1);
  std::thread([channel, host, port] {
    asio::io_context io;
    tcp::resolver resolver{io};
    boost::system::error_code error;
    const auto results = resolver.resolve(host, std::to_string(port), error);
    std::vector<tcp::endpoint> found;
    for (const auto& entry : results) {
      found.push_back(entry.endpoint());
    }
    std::ignore = channel->try_send(error, std::move(found));
  }).detach();
  auto [error, found] = co_await channel->async_receive(token());
  if (error) {
    co_return std::unexpected(error.message());
  }
  co_return std::move(found);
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

// hyper-util's `HttpConnector` and reqwest's TLS layer under one connect timeout: resolution (for
// a host name), TCP, the TLS handshake.
asio::awaitable<std::expected<std::unique_ptr<Connection>, HttpError>>
connect(std::shared_ptr<ClientState> state, Target target) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const auto budget =
      std::min(state->options.connect_timeout.value_or(NO_CONNECT_TIMEOUT), NO_CONNECT_TIMEOUT);
  const auto deadline = std::chrono::steady_clock::now() + budget;
  const auto remaining = [&deadline] { return deadline - std::chrono::steady_clock::now(); };
  const auto failed = [&target, &deadline](bool timeout = false) {
    return std::unexpected(HttpError{
        .kind = HttpError::Kind::Request,
        .url = target.url,
        .timeout = timeout || std::chrono::steady_clock::now() >= deadline,
        .connect = true,
    });
  };

  std::vector<tcp::endpoint> endpoints;
  if (target.host_is_ip) {
    endpoints.emplace_back(asio::ip::make_address(target.host), target.port);
  } else {
    auto lookup = state->options.resolver
                      ? state->options.resolver->resolve(target.host, target.port)
                      : system_resolve(executor, target.host, target.port);
    auto [thrown, found] = co_await asio::co_spawn(executor, std::move(lookup),
                                                   asio::cancel_after(remaining(), token()));
    if (thrown || !found || found->empty()) {
      co_return failed();
    }
    endpoints = std::move(*found);
    for (auto& endpoint : endpoints) {
      endpoint.port(target.port);
    }
  }

  auto attempt = co_await connect_tcp(std::move(endpoints), budget, deadline);
  if (!attempt.socket) {
    co_return failed(attempt.timeout);
  }
  auto connection = std::make_unique<Connection>(executor);
  connection->socket = std::move(*attempt.socket);
  set_socket_options(connection->socket);

  if (target.tls) {
    connection->tls =
        std::make_unique<asio::ssl::stream<tcp::socket&>>(connection->socket, state->tls_context);
    // webpki's name check: subject alternative names only, a wildcard only as a whole label.
    SSL* ssl = connection->tls->native_handle();
    SSL_set_hostflags(ssl,
                      X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS | X509_CHECK_FLAG_NEVER_CHECK_SUBJECT);
    const bool checked =
        target.host_is_ip
            ? X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), target.host.c_str()) == 1
            : SSL_set_tlsext_host_name(ssl, target.host.c_str()) == 1 &&
                  SSL_set1_host(ssl, target.host.c_str()) == 1;
    if (!checked) {
      co_return failed();
    }
    auto [error] = co_await connection->tls->async_handshake(
        asio::ssl::stream_base::client, asio::cancel_after(remaining(), token()));
    if (error) {
      co_return failed();
    }
  }
  connection->key = target.key;
  co_return connection;
}

beast::http::request<beast::http::string_body> request_message(Target& target) {
  beast::http::request<beast::http::string_body> message;
  if (const auto verb = beast::http::string_to_verb(target.method);
      verb != beast::http::verb::unknown) {
    message.method(verb);
  } else {
    message.method_string(target.method);
  }
  message.target(target.target);
  message.version(11);
  for (const auto& [name, value] : target.headers.entries()) {
    message.insert(name, value);
  }
  // hyper writes a length for a body of known size, and for an empty one of a method that defines
  // a payload.
  const bool payload_method =
      target.method == "POST" || target.method == "PUT" || target.method == "PATCH";
  if (target.headers.get("content-length") == nullptr && (!target.body.empty() || payload_method)) {
    message.insert("content-length", std::to_string(target.body.size()));
  }
  message.body() = std::move(target.body);
  return message;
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

void ResponseState::finish() {
  if (connection && !failed && parser->keep_alive() && connection->buffer.size() == 0) {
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
}

asio::awaitable<std::expected<Response, HttpError>>
ClientState::send(std::shared_ptr<ClientState> self, Request request) {
  auto prepared = prepare(*self, std::move(request));
  if (!prepared) {
    co_return std::unexpected(std::move(prepared.error()));
  }
  Target target = std::move(*prepared);
  const auto request_error = [&target] {
    return std::unexpected(HttpError{.kind = HttpError::Kind::Request, .url = target.url});
  };

  auto connection = self->pool->checkout(target.key);
  if (!connection) {
    // On a strand of its own: a timed cancellation (`cancel_after`) is safe only when its timer
    // and the operation it bounds complete on one strand, which a multi-threaded executor does
    // not give.
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto executor = co_await asio::this_coro::executor;
    auto [thrown, made] =
        co_await asio::co_spawn(asio::make_strand(executor), connect(self, target), token());
    if (thrown) {
      std::rethrow_exception(thrown);
    }
    if (!made) {
      co_return std::unexpected(std::move(made.error()));
    }
    connection = std::move(*made);
  }

  const bool head = target.method == "HEAD";
  const auto message = request_message(target);
  boost::system::error_code error;
  if (connection->tls) {
    std::tie(error, std::ignore) =
        co_await beast::http::async_write(*connection->tls, message, token());
  } else {
    std::tie(error, std::ignore) =
        co_await beast::http::async_write(connection->socket, message, token());
  }
  if (error) {
    co_return request_error();
  }

  // An informational head (1xx but 101) is skipped, as hyper does.
  std::unique_ptr<ResponseParser> parser;
  while (true) {
    parser = new_parser(head);
    if (connection->tls) {
      std::tie(error, std::ignore) = co_await beast::http::async_read_header(
          *connection->tls, connection->buffer, *parser, token());
    } else {
      std::tie(error, std::ignore) = co_await beast::http::async_read_header(
          connection->socket, connection->buffer, *parser, token());
    }
    if (error) {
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
  if (state->parser->is_done()) {
    state->finish();
  }
  co_return Response{std::move(state)};
}

} // namespace detail

Response::Response(std::unique_ptr<detail::ResponseState> state) : state_(std::move(state)) {}
Response::Response(Response&& other) noexcept = default;
Response& Response::operator=(Response&& other) noexcept = default;
Response::~Response() = default;

std::uint16_t Response::status() const { return state_->status; }

const HeaderMap& Response::headers() const { return state_->headers; }

asio::awaitable<std::expected<std::optional<std::string>, HttpError>> Response::chunk() {
  detail::ResponseState& state = *state_;
  if (state.failed) {
    co_return detail::decode_error();
  }
  std::string bytes(detail::CHUNK_BYTES, '\0');
  while (state.connection) {
    if (state.parser->is_done()) {
      state.finish();
      break;
    }
    auto& body = state.parser->get().body();
    body.data = bytes.data();
    body.size = bytes.size();
    body.more = true;
    boost::system::error_code error;
    detail::Connection& connection = *state.connection;
    if (connection.tls) {
      std::tie(error, std::ignore) = co_await beast::http::async_read_some(
          *connection.tls, connection.buffer, *state.parser, detail::token());
    } else {
      std::tie(error, std::ignore) = co_await beast::http::async_read_some(
          connection.socket, connection.buffer, *state.parser, detail::token());
    }
    if (error && error != beast::http::error::need_buffer) {
      state.failed = true;
      state.connection.reset();
      co_return detail::decode_error();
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

asio::awaitable<std::expected<std::string, HttpError>> Response::text() {
  std::string body;
  while (true) {
    auto next = co_await chunk();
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

Client::Client(ClientOptions options)
    : state_(std::make_shared<detail::ClientState>(std::move(options))) {}

asio::awaitable<std::expected<Response, HttpError>> Client::send(Request request) {
  co_return co_await detail::ClientState::send(state_, std::move(request));
}

} // namespace eros::llm::http
