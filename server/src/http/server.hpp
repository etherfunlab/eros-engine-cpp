// SPDX-License-Identifier: MIT
#pragma once

// `axum::serve` over hyper 1.11.1's HTTP/1 server, as far as a client can see it.
//
// - Connections are persistent unless the request asks otherwise (`Connection: close`, or HTTP/1.0
//   without `Connection: keep-alive`); there is no idle or header timeout.
// - Response heads are hyper's: lower-case names in the response's order, then `content-length`
//   (from the whole body) or `transfer-encoding: chunked` (a stream), then `date`. `connection` is
//   written only where hyper writes it: `close` when an HTTP/1.1 connection ends, `keep-alive` to
//   an HTTP/1.0 client that asked for it.
// - A request hyper cannot parse is answered with a bare 400, or 431 for a head over hyper's read
//   buffer, and the connection closes.
// - A request body is read whole, up to the 2 MiB of axum's `DefaultBodyLimit`; past that the
//   request is marked (`Request::body_over_limit`), and the connection closes after the response,
//   as hyper does not reuse a connection whose body was left unread.
// - A handler that throws, as upstream's would panic, ends its connection with no response; the
//   server goes on. The panic's message goes to stderr, as Rust's panic hook writes it there.

#include "http/router.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/ip/tcp.hpp>

#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <string_view>

namespace eros::server::http {

// axum's `DefaultBodyLimit`.
inline constexpr std::size_t kBodyLimit = std::size_t{2} * 1024 * 1024;

// hyper's largest read buffer, where a request head must fit.
inline constexpr std::size_t kHeadLimit = 8192 + (4096 * 100);

// `tokio::net::TcpListener::bind(address)`: `address` read as Rust's `ToSocketAddrs` for `&str`
// reads it (`host:port`, the host an IP address or a name to look up), each address it gives tried
// in turn. The error is the Display of the `io::Error` of the last attempt.
std::expected<boost::asio::ip::tcp::acceptor, std::string>
bind(const boost::asio::any_io_executor& executor, std::string_view address);

// Accepts connections on `acceptor` for ever, each on a strand of its own. A failed accept is
// retried, after a second unless the error belonged to the connection, as axum retries it.
boost::asio::awaitable<void> serve(boost::asio::ip::tcp::acceptor acceptor,
                                   std::shared_ptr<const Router> router);

} // namespace eros::server::http
