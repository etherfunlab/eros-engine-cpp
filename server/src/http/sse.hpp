// SPDX-License-Identifier: MIT
#pragma once

// axum 0.8.9's `Sse` with `KeepAlive::new().interval(15 s).text("ping")`, behind upstream's
// `SseHeadersLayer`. Each frame is `data: <json>\n\n`; after a keep-alive interval with no frame a
// `: ping\n\n` comment goes out, and every frame or ping starts the interval again. The body is
// chunked and ends when the stream is closed, or when every copy of its sink is gone, as the stream
// of an unbounded channel ends when its last sender drops.
//
// What feeds a stream either goes on when the client leaves or ends with it, as upstream has it:
//
// - A task `spawn` (`task.hpp`) starts goes on: `sse_response` gives it a sink, whose events are
//   dropped once the client has gone. Chat turns, group sends and the video job are such.
// - A producer handed to `sse_response` is the stream itself, as an `async_stream` body is
//   upstream: it is cancelled when the client goes. Voice, speech and the composer are such.

#include "http/response.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/steady_timer.hpp>

#include <chrono>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace eros::server::http {

// Every SSE route upstream keeps its stream alive at this interval.
inline constexpr std::chrono::seconds kSseKeepAlive{15};

class SseSink;

// Sends a stream's events, which ends when it returns.
using SseProducer = std::function<boost::asio::awaitable<void>(SseSink)>;

namespace detail {

// What a sink hands the connection that writes the stream. Touched only on `executor`, the
// connection's strand.
struct SseChannel {
  SseChannel(const boost::asio::any_io_executor& executor,
             std::chrono::steady_clock::duration keep_alive)
      : executor(executor), wake(executor), keep_alive(keep_alive) {}

  boost::asio::any_io_executor executor;
  // The writer waits on it until the keep-alive is due; a sink cancels it to wake the writer.
  boost::asio::steady_timer wake;
  std::chrono::steady_clock::duration keep_alive;
  // Whole events, written in order.
  std::deque<std::string> events;
  bool closed = false;
  // The client is gone: events are dropped.
  bool abandoned = false;
  // What the body keeps until its last event is written or its client is seen to be gone, as a
  // stream's own locals live.
  std::shared_ptr<void> held;
  // The stream's own producer, until it is started.
  SseProducer producer;
  // Cancels the producer.
  boost::asio::cancellation_signal cancel;
  // What the producer threw, to be thrown once the events before it are written.
  std::exception_ptr failed;
};

// Starts the channel's producer, if it has one, as hyper first polls the body.
void start(const std::shared_ptr<SseChannel>& channel);

// Lets the stream go, as hyper drops a body, whether or not it was started or has ended: its events
// and what it holds are dropped, and its producer is cancelled.
void abandon(SseChannel& channel);

} // namespace detail

// A 200 response whose body is the stream `SseSink` feeds, with upstream's three headers:
// `content-type: text/event-stream`, `cache-control: no-cache, no-transform, private`,
// `x-accel-buffering: no`. `executor` is the handler's own (`asio::this_coro::executor`), the
// strand of the connection that writes the stream.
std::pair<Response, SseSink>
sse_response(const boost::asio::any_io_executor& executor,
             std::chrono::steady_clock::duration keep_alive = kSseKeepAlive);

// The same response, fed by `producer`: started once the head is written, on the connection's
// strand, and cancelled when the client goes. It is never started for a client that is gone by then
// or for a `HEAD` request.
//
// - A producer that is cancelled unwinds, and what it holds, a stream slot, say, is free after
//   that. After each await that can fail it calls `throw_if_cancelled` (`cancelled.hpp`), so that
//   it writes nothing a dropped stream would not have written.
// - One that throws ends the connection without the body's last chunk, as a stream that panics
//   does.
// - `producer` may be a coroutine lambda with captures: it is kept until the coroutine ends.
Response sse_response(const boost::asio::any_io_executor& executor, SseProducer producer,
                      std::chrono::steady_clock::duration keep_alive = kSseKeepAlive);

// The sending end of a stream: copies share it, and it may be used from any thread. Events sent
// after the client has gone are dropped, as an unbounded channel's sends succeed while the response
// body that would read them is gone.
class SseSink {
public:
  // One `data:` event whose text is `json`, compact JSON from the core writer.
  void send(std::string json) const;
  // Ends the stream after the events already sent.
  void close() const;

private:
  struct Sender;
  friend void detail::start(const std::shared_ptr<detail::SseChannel>& channel);
  friend std::pair<Response, SseSink> sse_response(const boost::asio::any_io_executor& executor,
                                                   std::chrono::steady_clock::duration keep_alive);

  explicit SseSink(std::shared_ptr<Sender> sender) : sender_(std::move(sender)) {}

  std::shared_ptr<Sender> sender_;
};

} // namespace eros::server::http
