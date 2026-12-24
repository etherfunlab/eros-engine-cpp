// SPDX-License-Identifier: MIT
#include "http/sse.hpp"

#include <boost/asio/post.hpp>

#include <chrono>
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

std::pair<Response, SseSink> sse_response(const asio::any_io_executor& executor,
                                          std::chrono::steady_clock::duration keep_alive) {
  auto channel = std::make_shared<detail::SseChannel>(executor, keep_alive);
  Response response{
      .status = 200,
      .headers =
          {
              {.name = "content-type", .value = "text/event-stream"},
              {.name = "cache-control", .value = "no-cache, no-transform, private"},
              {.name = "x-accel-buffering", .value = "no"},
          },
      .body = {},
      .stream = channel,
  };
  return {std::move(response), SseSink{std::make_shared<SseSink::Sender>(std::move(channel))}};
}

} // namespace eros::server::http
