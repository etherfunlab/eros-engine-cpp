// SPDX-License-Identifier: MIT
#pragma once

// What the tests of two writers at once share: a writer runs beside the test as a future, and the
// test, on the same thread, waits for it to reach a lock and then to finish.

#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <future>
#include <utility>

namespace eros::store::testing {

// Returns once `writers` connections to the test's database wait for a lock; fails when they do not
// within five seconds.
inline boost::asio::awaitable<void> until_waiting(Pool pool, std::int64_t writers) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await boost::asio::this_coro::executor;
  boost::asio::steady_timer timer(executor);
  std::int64_t waiting = 0;
  for (int tries = 0; waiting < writers && tries < 200; ++tries) {
    timer.expires_after(std::chrono::milliseconds(25));
    co_await timer.async_wait(boost::asio::use_awaitable);
    waiting = co_await scalar<std::int64_t>(
        pool, "SELECT count(*) FROM pg_stat_activity WHERE datname = current_database() AND "
              "wait_event_type = 'Lock'");
  }
  REQUIRE(waiting == writers);
}

// What `writer` returns; fails when it does not finish within five seconds. `get` on one that never
// finished would block the thread it runs on.
template <class T> boost::asio::awaitable<T> finished(std::future<T> writer) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await boost::asio::this_coro::executor;
  boost::asio::steady_timer timer(executor);
  for (int tries = 0;
       writer.wait_for(std::chrono::seconds(0)) != std::future_status::ready && tries < 200;
       ++tries) {
    timer.expires_after(std::chrono::milliseconds(25));
    co_await timer.async_wait(boost::asio::use_awaitable);
  }
  REQUIRE(writer.wait_for(std::chrono::seconds(0)) == std::future_status::ready);
  co_return writer.get();
}

} // namespace eros::store::testing
