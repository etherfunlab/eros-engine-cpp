// SPDX-License-Identifier: MIT
#pragma once

// `tokio::time::interval` with `MissedTickBehavior::Delay`, as upstream's sweepers tick.

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <chrono>

namespace eros::server::pipeline {

// The first tick is due at once, each other one `period` after the one before was due, or, when
// that one came late, `period` after it came. For one coroutine; `period` is more than zero.
class Interval {
public:
  Interval(const boost::asio::any_io_executor& executor, std::chrono::steady_clock::duration period)
      : timer_(executor), period_(period), due_(std::chrono::steady_clock::now()) {}

  // Waits for the next tick. A cancelled wait throws `operation_aborted` and takes no tick.
  boost::asio::awaitable<void> tick() {
    timer_.expires_at(due_);
    co_await timer_.async_wait(boost::asio::use_awaitable);
    // tokio takes a tick for late beyond 5 ms.
    const auto now = std::chrono::steady_clock::now();
    due_ = (now > due_ + std::chrono::milliseconds(5) ? now : due_) + period_;
  }

private:
  boost::asio::steady_timer timer_;
  std::chrono::steady_clock::duration period_;
  std::chrono::steady_clock::time_point due_;
};

} // namespace eros::server::pipeline
