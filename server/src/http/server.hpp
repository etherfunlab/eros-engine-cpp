// SPDX-License-Identifier: MIT
#pragma once

// `axum::serve` over hyper 1.11.1's HTTP/1 server, as far as a client can see it.
//
// - Connections are persistent unless the request asks otherwise (`Connection: close`, or HTTP/1.0
//   without `Connection: keep-alive`); there is no idle or header timeout.
// - Response heads are hyper's: lower-case names in the response's order, then `content-length`
//   (from the whole body) or `transfer-encoding: chunked` (a stream), then `date`. `connection` is
//   written only where hyper writes it: `close` to an HTTP/1.1 request that asked to close,
//   `keep-alive` to an HTTP/1.0 client that asked for it. A 204 or a 304 has no `content-length`,
//   except to a `HEAD`.
// - A 5xx is logged at ERROR as tower-http's `TraceLayer` logs it, `response failed` with its
//   status and latency.
// - A request hyper cannot parse is answered with a bare 400, or 431 for a head over hyper's read
//   buffer or of more than 100 headers, and the connection closes. How a head frames the body is
//   hyper's reading of `Transfer-Encoding` and `Content-Length` too (`head.hpp`); neither is among
//   the headers a handler sees.
// - A request body is read when a handler asks for it (`Request::read_body`), and `Expect:
//   100-continue` is answered then; unless the client waits for that, what has been read of the
//   body, or one read of what has arrived, is taken before the handler runs. After the response,
//   as much again is taken of what is left of the body, and the connection closes when that does
//   not end it or when reading it failed. The response head does not show this: it is written while
//   the request is still in hand.
// - A client that goes takes what is running for it with it, as hyper drops a handler's future or a
//   response's body: the handler, or the stream's producer (`sse.hpp`), is cancelled, with Asio's
//   `terminal` cancellation, and nothing more is written. What was started with `spawn`
//   (`task.hpp`) goes on.
//   hyper reads the connection to notice this, once the request's body has been read and until a
//   byte of the next request has come. It takes the end of what the client sends for the client's
//   leaving, since axum's `serve` leaves hyper's `half_close` off: a client that shuts down its
//   sending side before the response has been written gets no more of it.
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

// hyper's largest read buffer: a request head must fit in it, and no read takes more.
inline constexpr std::size_t kHeadLimit = 8192 + (4096 * 100);

// `tokio::net::TcpListener::bind(address)`: `address` read as Rust's `ToSocketAddrs` for `&str`
// reads it (`host:port`, the host an IP address or a name to look up), each address it gives tried
// in turn. The error is the Display of the `io::Error` of the last attempt.
std::expected<boost::asio::ip::tcp::acceptor, std::string>
bind(const boost::asio::any_io_executor& executor, std::string_view address);

// Accepts connections on `acceptor` for ever, each on a strand of its own. A failed accept is
// retried as axum retries it: at once when the error belonged to the connection, else after a
// second, the error first logged at ERROR as `accept error: <io::Error>` with axum's target,
// `axum::serve::listener`.
boost::asio::awaitable<void> serve(boost::asio::ip::tcp::acceptor acceptor,
                                   std::shared_ptr<const Router> router);

} // namespace eros::server::http
