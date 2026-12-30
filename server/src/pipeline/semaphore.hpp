// SPDX-License-Identifier: MIT
#pragma once

// `tokio::sync::Semaphore` behind an `Arc`, with its owned permits.

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/error_code.hpp>
#include <boost/system/system_error.hpp>

#include <cstddef>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>

namespace eros::server::pipeline {

// Hands out `permits` permits, to waiters in the order they came. May be used from any thread, and
// may go before its permits do. With no permits at all, `try_acquire` never gives one.
//
// The context must outlive every wait for a permit: destroying one while `acquire` waits on it ends
// in undefined behaviour, where a permit comes back to the channel Asio has already shut down. Let
// the waiters end, or cancel them and run the context until they have, before it goes.
class Semaphore {
  // Holds the free permits.
  using Channel = boost::asio::experimental::concurrent_channel<void(boost::system::error_code)>;

public:
  // One permit, given back when this is destroyed, on whatever thread.
  class Permit {
  public:
    // No permit.
    Permit() = default;
    Permit(const Permit&) = delete;
    Permit& operator=(const Permit&) = delete;
    Permit(Permit&&) noexcept = default;
    Permit& operator=(Permit&& other) noexcept {
      Permit(std::move(other)).free_.swap(free_);
      return *this;
    }
    // Only allocation fails here, which ends the process as it does in Rust.
    // NOLINTNEXTLINE(bugprone-exception-escape)
    ~Permit() {
      if (free_) {
        std::ignore = free_->try_send(boost::system::error_code{});
      }
    }

  private:
    friend class Semaphore;
    explicit Permit(std::shared_ptr<Channel> free) : free_(std::move(free)) {}

    std::shared_ptr<Channel> free_;
  };

  Semaphore(const boost::asio::any_io_executor& executor, std::size_t permits)
      : free_(std::make_shared<Channel>(executor, permits)) {
    for (std::size_t i = 0; i < permits; ++i) {
      std::ignore = free_->try_send(boost::system::error_code{});
    }
  }

  // `try_acquire_owned`: a permit, if one is free now.
  std::optional<Permit> try_acquire() {
    if (free_->try_receive([](boost::system::error_code) {})) {
      return Permit(free_);
    }
    return std::nullopt;
  }

  // `acquire_owned`: waits for a permit. A cancelled wait throws `operation_aborted`, and the
  // permit it would have had goes to the next waiter.
  boost::asio::awaitable<Permit> acquire() {
    const std::shared_ptr<Channel> free = free_;
    const auto [error] =
        co_await free->async_receive(boost::asio::as_tuple(boost::asio::use_awaitable));
    if (error) {
      throw boost::system::system_error(boost::asio::error::operation_aborted);
    }
    co_return Permit(free);
  }

private:
  std::shared_ptr<Channel> free_;
};

} // namespace eros::server::pipeline
