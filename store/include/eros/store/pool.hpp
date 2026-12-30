// SPDX-License-Identifier: MIT
#pragma once

// The connection pool: sqlx-core 0.8.6's `Pool<Postgres>`, with upstream's `pool::build`.
//
// A pool is bound to the execution context of the executor it is made with, and opens every
// connection there. Its handles, and the connections it hands out, may be used from any thread
// that runs that context; a connection is used by one coroutine at a time. Acquirers must run on
// that same context: a connection is never handed to another. The context must outlive the pool
// and every connection taken from it.
//
// Waiters are served first come, first served. A returned connection is pinged, as sqlx's release
// does, and goes back to the idle set; one returned inside a transaction is rolled back first, as
// sqlx's dropped `Transaction` is. One that was cancelled mid-query or has a result left unread, or
// whose rollback or ping fails, is closed, and the pool may open another in its place. While a pool
// lives it keeps a timer on its context for sqlx's idle reaper, so the context runs until the last
// handle and connection are gone.

#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/options.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>

namespace eros::store {

namespace detail {
struct PoolState;
struct PoolAccess;
} // namespace detail

// sqlx's `PoolOptions` defaults, and upstream's `before_acquire` hook as `ping_after_idle`.
struct PoolOptions {
  std::uint32_t max_connections = 10;
  // Kept open by the idle reaper and on each discard, as sqlx's `min_connections_maintenance`.
  std::uint32_t min_connections = 0;
  // The whole acquire, waiting and connecting included; past it the acquire fails with
  // `ErrorKind::PoolTimedOut`.
  std::chrono::milliseconds acquire_timeout{30000};
  // An idle connection is closed by the reaper once idle longer than this.
  std::optional<std::chrono::milliseconds> idle_timeout{600000};
  // A connection is closed on its return, or by the reaper, once older than this.
  std::optional<std::chrono::milliseconds> max_lifetime{1800000};
  // When `test_before_acquire` is false: an idle connection is pinged before it is handed out once
  // it has been idle this long or longer, and discarded when the ping fails.
  std::chrono::milliseconds ping_after_idle{0};
  // Every idle connection is pinged before it is handed out, and discarded when the ping fails.
  bool test_before_acquire = true;
};

// A connection taken from a pool, as sqlx's `PoolConnection`. Destroying it returns the connection
// to the pool, which rolls back a transaction left open; it closes one that was cancelled mid-query
// or has a result left unread.
class PoolConnection {
public:
  // No connection. Asio's `co_spawn` needs a result it can default-construct.
  PoolConnection();
  PoolConnection(PoolConnection&& other) noexcept;
  // Returns the connection this one held first.
  PoolConnection& operator=(PoolConnection&& other) noexcept;
  PoolConnection(const PoolConnection&) = delete;
  PoolConnection& operator=(const PoolConnection&) = delete;
  ~PoolConnection();

  Connection& operator*() { return connection_; }
  Connection* operator->() { return &connection_; }

private:
  friend struct detail::PoolAccess;
  PoolConnection(std::shared_ptr<detail::PoolState> pool, Connection connection,
                 std::chrono::steady_clock::time_point created_at);
  void give_back() noexcept;

  // Set while this holds a connection, which counts in the pool's `size()`.
  std::shared_ptr<detail::PoolState> pool_;
  Connection connection_;
  std::chrono::steady_clock::time_point created_at_;
};

// `PgPool`: a shared handle; copies are the same pool.
class Pool {
public:
  // `PgPoolOptions::connect_with`: the pool, with `min_connections` opened and then one connection
  // acquired and put back idle, within `acquire_timeout`. Connections are opened on `executor`.
  static boost::asio::awaitable<std::expected<Pool, Error>>
  connect(boost::asio::any_io_executor executor, ConnectOptions options, PoolOptions pool_options);

  // No pool: nothing may be called on it. Asio's `co_spawn` needs a result it can
  // default-construct.
  Pool();

  // `Pool::acquire`: an idle connection, else a new one when the pool is below
  // `max_connections`, else the first one returned to the pool after the waiters ahead of this
  // one. Fails with `ErrorKind::PoolTimedOut` after `acquire_timeout`. Precondition: the calling
  // coroutine runs on the pool's execution context.
  [[nodiscard]] boost::asio::awaitable<std::expected<PoolConnection, Error>> acquire() const;

  // The connections open, idle or in use, and those being opened.
  [[nodiscard]] std::size_t size() const;
  // The connections idle in the pool.
  [[nodiscard]] std::size_t num_idle() const;

private:
  friend struct detail::PoolAccess;
  explicit Pool(std::shared_ptr<detail::PoolState> state);

  std::shared_ptr<detail::PoolState> state_;
};

// Upstream's `pool::build`: at most 20 connections, a 5 s acquire timeout, and no test before
// acquire; a connection idle for 60 s or more is pinged before it is handed out.
boost::asio::awaitable<std::expected<Pool, Error>> build(boost::asio::any_io_executor executor,
                                                         std::string database_url);

// The same pool for options that `parse_url` has already given, read from an environment of the
// caller's choosing.
boost::asio::awaitable<std::expected<Pool, Error>> build(boost::asio::any_io_executor executor,
                                                         ConnectOptions options);

} // namespace eros::store
