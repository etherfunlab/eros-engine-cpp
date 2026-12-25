// SPDX-License-Identifier: MIT
#pragma once

// `tokio::sync::Notify`, as far as upstream uses it: `notify_one` and `notified`.

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/error_code.hpp>
#include <boost/system/system_error.hpp>

#include <tuple>

namespace eros::server::pipeline {

// Wakes one waiter. May be used from any thread; it outlives its waiters.
//
// A worker waits for its tick or a wake with Asio's `||`, which cancels the loser and takes the
// stored permit no more than once:
//
//     using namespace asio::experimental::awaitable_operators;
//     co_await (interval.tick() || notify.notified());
class Notify {
public:
  explicit Notify(const boost::asio::any_io_executor& executor) : permit_(executor, 1) {}

  // Wakes a waiter, or, when there is none, stores one permit for the next: a second is not kept.
  void notify_one() { std::ignore = permit_.try_send(boost::system::error_code{}); }

  // Waits for a `notify_one`, or takes the stored permit at once. A cancelled wait throws
  // `operation_aborted`.
  boost::asio::awaitable<void> notified() {
    const auto [error] =
        co_await permit_.async_receive(boost::asio::as_tuple(boost::asio::use_awaitable));
    if (error) {
      throw boost::system::system_error(boost::asio::error::operation_aborted);
    }
  }

private:
  boost::asio::experimental::concurrent_channel<void(boost::system::error_code)> permit_;
};

} // namespace eros::server::pipeline
