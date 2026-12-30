// SPDX-License-Identifier: MIT
#include "http/sse.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/post.hpp>

#include <chrono>
#include <exception>
#include <memory>
#include <string>
#include <utility>

namespace eros::server::http {

namespace asio = boost::asio;

// The channel's sending side; the stream ends when the last copy of the sink lets it go.
struct SseSink::Sender {
  explicit Sender(std::shared_ptr<detail::SseChannel> channel) : channel(std::move(channel)) {}
  Sender(const Sender&) = delete;
  Sender& operator=(const Sender&) = delete;
  Sender(Sender&&) = delete;
  Sender& operator=(Sender&&) = delete;
  // Only allocation fails here, which ends the process as it does in Rust.
  // NOLINTNEXTLINE(bugprone-exception-escape)
  ~Sender() { close(channel); }

  // Ends the stream after what was sent before. Posted, as every touch of the channel is, to the
  // strand that writes it, in the order of the calls.
  static void close(const std::shared_ptr<detail::SseChannel>& channel) {
    asio::post(channel->executor, [channel] {
      channel->closed = true;
      channel->wake.cancel();
    });
  }

  std::shared_ptr<detail::SseChannel> channel;
};

namespace {

// Runs `producer`, and reports what it throws after the events it sent; `sink` ends the stream
// after that.
asio::awaitable<void> produce(std::shared_ptr<detail::SseChannel> channel, SseProducer producer,
                              SseSink sink) {
  std::exception_ptr failed;
  try {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await producer(sink);
  } catch (...) {
    failed = std::current_exception();
  }
  if (failed) {
    asio::post(channel->executor, [channel, failed] {
      channel->failed = failed;
      channel->wake.cancel();
    });
  }
}

} // namespace

void detail::start(const std::shared_ptr<SseChannel>& channel) {
  if (!channel->producer) {
    return;
  }
  // The handler keeps the channel, and so the signal, until the coroutine is done with its slot.
  asio::co_spawn(channel->executor,
                 produce(channel, std::exchange(channel->producer, nullptr),
                         SseSink{std::make_shared<SseSink::Sender>(channel)}),
                 asio::bind_cancellation_slot(channel->cancel.slot(),
                                              [channel](const std::exception_ptr& /*none*/) {}));
}

void detail::abandon(SseChannel& channel) {
  channel.abandoned = true;
  channel.events.clear();
  channel.held.reset();
  channel.producer = nullptr;
  channel.cancel.emit(asio::cancellation_type::terminal);
}

void SseSink::send(std::string json) const {
  // axum writes `data: `, the text and a new line, and a blank line to end the event; compact JSON
  // holds no line break of its own.
  json.insert(0, "data: ");
  json += "\n\n";
  asio::post(sender_->channel->executor,
             [channel = sender_->channel, event = std::move(json)] mutable {
               if (channel->closed || channel->abandoned) {
                 return;
               }
               channel->events.push_back(std::move(event));
               channel->wake.cancel();
             });
}

void SseSink::close() const { Sender::close(sender_->channel); }

namespace {

Response stream_response(std::shared_ptr<detail::SseChannel> channel) {
  return {
      .status = 200,
      .headers =
          {
              {.name = "content-type", .value = "text/event-stream"},
              {.name = "cache-control", .value = "no-cache, no-transform, private"},
              {.name = "x-accel-buffering", .value = "no"},
          },
      .body = {},
      .stream = std::move(channel),
  };
}

} // namespace

std::pair<Response, SseSink> sse_response(const asio::any_io_executor& executor,
                                          std::chrono::steady_clock::duration keep_alive) {
  auto channel = std::make_shared<detail::SseChannel>(executor, keep_alive);
  return {stream_response(channel), SseSink{std::make_shared<SseSink::Sender>(channel)}};
}

Response sse_response(const asio::any_io_executor& executor, SseProducer producer,
                      std::chrono::steady_clock::duration keep_alive) {
  auto channel = std::make_shared<detail::SseChannel>(executor, keep_alive);
  channel->producer = std::move(producer);
  return stream_response(std::move(channel));
}

} // namespace eros::server::http
