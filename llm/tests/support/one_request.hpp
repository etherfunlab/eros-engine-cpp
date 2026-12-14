// SPDX-License-Identifier: MIT
#pragma once

// A one-shot HTTP server for tests that read the bytes a client sends: it takes one request and
// answers a 200 with the body it was given.

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/error_code.hpp>

#include <chrono>
#include <cstddef>
#include <future>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace eros::llm::testing {

// A one-shot server on a port of its own: it takes one request, hands back its bytes as sent, and
// answers `body` as a 200 JSON reply.
class OneRequest {
public:
  explicit OneRequest(std::string body)
      : acceptor_(io_, {boost::asio::ip::make_address("127.0.0.1"), 0}),
        raw_(std::async(std::launch::async,
                        [this, reply = std::move(body)] { return serve(reply); })) {}

  // A test that fails before its request arrives must not hang on the accept: a connection of
  // our own ends it.
  // The wake-up is the test's own cleanup: an exception out of it ends the run, which is how a
  // broken test should end. NOLINTNEXTLINE(bugprone-exception-escape)
  ~OneRequest() {
    if (raw_.valid() && raw_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
      boost::asio::io_context wake;
      boost::asio::ip::tcp::socket socket(wake);
      boost::system::error_code ignored;
      // The error code is the point of this overload: a refused wake-up leaves nothing to wake.
      // NOLINTNEXTLINE(bugprone-unused-return-value)
      socket.connect(acceptor_.local_endpoint(), ignored);
    }
  }
  OneRequest(const OneRequest&) = delete;
  OneRequest& operator=(const OneRequest&) = delete;
  OneRequest(OneRequest&&) = delete;
  OneRequest& operator=(OneRequest&&) = delete;

  // The URL of the server, `/embed` unless another path is named.
  [[nodiscard]] std::string url(std::string_view path = "/embed") const {
    return "http://127.0.0.1:" + std::to_string(acceptor_.local_endpoint().port()) +
           std::string{path};
  }

  std::string raw() { return raw_.get(); }

private:
  std::string serve(const std::string& reply) {
    boost::asio::ip::tcp::socket socket(io_);
    acceptor_.accept(socket);
    boost::asio::streambuf buffer;
    const std::size_t head_size = boost::asio::read_until(socket, buffer, "\r\n\r\n");
    std::string received{boost::asio::buffers_begin(buffer.data()),
                         boost::asio::buffers_begin(buffer.data()) +
                             static_cast<std::ptrdiff_t>(head_size)};
    buffer.consume(head_size);
    constexpr std::string_view LENGTH = "content-length: ";
    const std::size_t at = received.find(LENGTH);
    if (at == std::string::npos) {
      throw std::runtime_error("the request has no content-length");
    }
    const std::size_t length = std::stoul(received.substr(at + LENGTH.size()));
    if (buffer.size() < length) {
      boost::asio::read(socket, buffer, boost::asio::transfer_exactly(length - buffer.size()));
    }
    received.append(boost::asio::buffers_begin(buffer.data()),
                    boost::asio::buffers_begin(buffer.data()) +
                        static_cast<std::ptrdiff_t>(length));
    const std::string answer =
        "HTTP/1.1 200 OK\r\ncontent-type: application/json\r\ncontent-length: " +
        std::to_string(reply.size()) + "\r\nconnection: close\r\n\r\n" + reply;
    boost::asio::write(socket, boost::asio::buffer(answer));
    return received;
  }

  boost::asio::io_context io_;
  boost::asio::ip::tcp::acceptor acceptor_;
  std::future<std::string> raw_;
};

} // namespace eros::llm::testing
