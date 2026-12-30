// SPDX-License-Identifier: MIT
#pragma once

// Awaiting store operations in tests: the value of one that must succeed, and locks held until
// other sessions wait for them.

#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <string>
#include <type_traits>
#include <utility>

namespace eros::store::testing {

// The value of `operation`; a test whose operation fails stops here with the error's text.
template <class T>
boost::asio::awaitable<T> ok(boost::asio::awaitable<std::expected<T, Error>> operation) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto result = co_await std::move(operation);
  if (!result) {
    FAIL(to_string(result.error()));
  }
  if constexpr (!std::is_void_v<T>) {
    co_return std::move(*result);
  }
}

// Returns once `sessions` sessions of this database wait for locks; fails the test after ten
// seconds.
inline boost::asio::awaitable<void> wait_for_lock_wait(Pool pool, std::int64_t sessions = 1) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await ok(pool.acquire());
  boost::asio::steady_timer timer(co_await boost::asio::this_coro::executor);
  for (int tries = 0; tries < 1000; ++tries) {
    const bool waiting = co_await ok(
        query_scalar<bool>("SELECT count(*) >= $1 FROM pg_stat_activity WHERE datname = "
                           "current_database() AND wait_event_type = 'Lock'")
            .bind(sessions)
            .fetch_one(*connection));
    if (waiting) {
      co_return;
    }
    timer.expires_after(std::chrono::milliseconds(10));
    co_await timer.async_wait(boost::asio::use_awaitable);
  }
  FAIL("too few sessions waited for a lock");
}

// A connection inside a transaction that has run `sql`, and holds the locks it took.
inline boost::asio::awaitable<PoolConnection> hold(Pool pool, std::string sql) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await ok(pool.acquire());
  co_await ok(begin(*connection));
  co_await ok(execute_script(*connection, std::move(sql)));
  co_return connection;
}

// Commits the transaction of `holder` once `sessions` sessions wait for locks.
inline boost::asio::awaitable<void> commit_once_waited_on(Pool pool, Connection* holder,
                                                          std::int64_t sessions = 1) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await wait_for_lock_wait(pool, sessions);
  co_await ok(commit(*holder));
}

} // namespace eros::store::testing
