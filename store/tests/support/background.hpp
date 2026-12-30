// SPDX-License-Identifier: MIT
#pragma once

// A second statement running beside the test's coroutine, and waiting until it blocks on a lock.

#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <chrono>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

namespace eros::store::testing {

inline boost::asio::awaitable<void> pause() {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  boost::asio::steady_timer timer(co_await boost::asio::this_coro::executor);
  timer.expires_after(std::chrono::milliseconds(10));
  co_await timer.async_wait(boost::asio::use_awaitable);
}

// Starts `task` on `executor`. What it returns is set once it is done.
template <class T>
std::shared_ptr<const std::optional<T>> start(const boost::asio::any_io_executor& executor,
                                              boost::asio::awaitable<T> task) {
  auto result = std::make_shared<std::optional<T>>();
  boost::asio::co_spawn(executor, std::move(task),
                        [result](const std::exception_ptr& error, T value) {
                          if (error) {
                            std::rethrow_exception(error);
                          }
                          *result = std::move(value);
                        });
  return result;
}

// Waits, for at most ten seconds, until what `start` started is done.
template <class T>
boost::asio::awaitable<T> finish(std::shared_ptr<const std::optional<T>> result) {
  for (int i = 0; i < 1000 && !*result; ++i) {
    co_await pause();
  }
  co_return must(*result);
}

// Waits, for at most ten seconds, until a session of the database waits on a lock.
inline boost::asio::awaitable<void> wait_for_lock_wait(Pool pool) {
  for (int i = 0; i < 1000; ++i) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto waiting = co_await scalar<std::int64_t>(
        pool, "SELECT count(*) FROM pg_stat_activity WHERE datname = current_database() AND "
              "wait_event_type = 'Lock'");
    if (waiting > 0) {
      co_return;
    }
    co_await pause();
  }
  throw std::runtime_error("no statement waited on a lock");
}

} // namespace eros::store::testing
