// SPDX-License-Identifier: MIT
#include "eros/store/pool.hpp"

#include "connection_internal.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/options.hpp"
#include "eros/store/query.hpp"
#include "support/test_database.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/error_code.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <libpq-fe.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace asio = boost::asio;
using namespace eros::store;
using eros::store::testing::run;
using eros::store::testing::TestDatabase;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {

asio::awaitable<void> sleep_for(Clock::duration duration) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  asio::steady_timer timer(executor, duration);
  co_await timer.async_wait(asio::use_awaitable);
}

// sqlx's `query(sql).fetch_one(&pool)`: a connection acquired for the one statement.
asio::awaitable<std::expected<Row, Error>> fetch_one_on(Pool pool, std::string sql) {
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query(std::move(sql)).fetch_one(**connection);
}

// The pooled connection's server-side pid, acquired and released.
asio::awaitable<std::int32_t> backend_pid(Pool pool) {
  auto row = co_await fetch_one_on(pool, "SELECT pg_backend_pid()");
  co_return row.value().get<std::int32_t>(0).value();
}

// Waits until the pool's connections are all parked idle: releases are returned on a coroutine of
// their own. False after 5 s.
asio::awaitable<bool> settled(Pool pool) {
  const auto deadline = Clock::now() + 5s;
  while (pool.num_idle() == 0 || pool.num_idle() != pool.size()) {
    if (Clock::now() > deadline) {
      co_return false;
    }
    co_await sleep_for(5ms);
  }
  co_return true;
}

// Upstream's `one_conn_pool`.
PoolOptions one_conn(std::chrono::milliseconds ping_after_idle) {
  PoolOptions options;
  options.test_before_acquire = false;
  options.ping_after_idle = ping_after_idle;
  options.max_connections = 1;
  options.acquire_timeout = 5s;
  return options;
}

struct KillOutcome {
  bool settled = false;
  std::int32_t pid = 0;
  std::expected<Row, Error> after_kill =
      std::unexpected(Error{.kind = ErrorKind::RowNotFound, .message = {}});
  std::int32_t pid_after = 0;
};

// Upstream's two tests: the pool's one connection is used, parked, killed from another session,
// then `wait` passes and `SELECT 1` runs through the pool.
asio::awaitable<KillOutcome> kill_idle(ConnectOptions options, std::chrono::milliseconds threshold,
                                       std::chrono::milliseconds wait) {
  const auto executor = co_await asio::this_coro::executor;
  auto killer = (co_await Connection::connect(options)).value();
  const Pool pool = (co_await Pool::connect(executor, options, one_conn(threshold))).value();
  KillOutcome outcome;
  outcome.pid = co_await backend_pid(pool);
  outcome.settled = co_await settled(pool);
  auto killed = co_await query("SELECT pg_terminate_backend($1)").bind(outcome.pid).execute(killer);
  REQUIRE(killed);
  co_await sleep_for(wait);
  outcome.after_kill = co_await fetch_one_on(pool, "SELECT 1");
  if (outcome.after_kill) {
    outcome.pid_after = co_await backend_pid(pool);
  }
  co_return outcome;
}

struct BuiltOutcome {
  std::expected<Row, Error> row =
      std::unexpected(Error{.kind = ErrorKind::RowNotFound, .message = {}});
  std::size_t size = 0;
  std::size_t num_idle = 0;
};

// `build` from options already parsed: the pool starts with the one connection that proved the
// settings, idle.
asio::awaitable<BuiltOutcome> built_from_options(ConnectOptions options) {
  const auto executor = co_await asio::this_coro::executor;
  const Pool pool = (co_await build(executor, std::move(options))).value();
  BuiltOutcome outcome;
  outcome.size = pool.size();
  outcome.num_idle = pool.num_idle();
  outcome.row = co_await fetch_one_on(pool, "SELECT 1");
  co_return outcome;
}

struct TimeoutOutcome {
  std::expected<void, Error> second;
  Clock::duration took{};
};

asio::awaitable<TimeoutOutcome> second_acquire(ConnectOptions options) {
  const auto executor = co_await asio::this_coro::executor;
  PoolOptions pool_options;
  pool_options.max_connections = 1;
  pool_options.acquire_timeout = 200ms;
  const Pool pool = (co_await Pool::connect(executor, std::move(options), pool_options)).value();
  auto held = co_await pool.acquire();
  REQUIRE(held);
  const auto start = Clock::now();
  auto second = co_await pool.acquire();
  TimeoutOutcome outcome;
  outcome.took = Clock::now() - start;
  if (!second) {
    outcome.second = std::unexpected(std::move(second.error()));
  }
  co_return outcome;
}

enum class Dirt : std::uint8_t { CancelledQuery, CancelledInTransaction, UnreadResult };

struct DirtyOutcome {
  bool clean_before_drop = true;
  std::size_t size_before = 0;
  std::size_t size_after = 0;
  std::int32_t pid = 0;
  std::int32_t pid_after = 0;
};

asio::awaitable<void> make_dirty(Connection* connection, Dirt dirt) {
  const auto executor = co_await asio::this_coro::executor;
  if (dirt == Dirt::CancelledInTransaction) {
    const auto begun = co_await begin(*connection);
    REQUIRE(begun);
  }
  switch (dirt) {
  case Dirt::CancelledQuery:
  case Dirt::CancelledInTransaction: {
    auto [thrown, done] =
        co_await asio::co_spawn(executor, query("SELECT pg_sleep(10)").fetch_all(*connection),
                                asio::cancel_after(50ms, asio::as_tuple(asio::use_awaitable)));
    REQUIRE(!thrown);
    REQUIRE(!done);
    break;
  }
  case Dirt::UnreadResult:
    REQUIRE(PQsendQuery(detail::ConnectionAccess::state(*connection)->conn, "SELECT 1") == 1);
    break;
  }
}

asio::awaitable<DirtyOutcome> drop_dirty(ConnectOptions options, Dirt dirt) {
  const auto executor = co_await asio::this_coro::executor;
  PoolOptions pool_options;
  pool_options.max_connections = 1;
  const Pool pool = (co_await Pool::connect(executor, std::move(options), pool_options)).value();
  DirtyOutcome outcome;
  {
    auto connection = (co_await pool.acquire()).value();
    outcome.pid =
        (co_await query_scalar<std::int32_t>("SELECT pg_backend_pid()").fetch_one(*connection))
            .value();
    outcome.size_before = pool.size();
    co_await make_dirty(&*connection, dirt);
    outcome.clean_before_drop = connection->is_clean();
  }
  outcome.size_after = pool.size();
  outcome.pid_after = co_await backend_pid(pool);
  co_return outcome;
}

struct RolledBackOutcome {
  std::size_t size_after = 0;
  std::int32_t pid = 0;
  std::int32_t pid_after = 0;
  bool clean_after = false;
  bool lock_free = false;
  std::int64_t rows = -1;
};

// A connection dropped inside a transaction that holds a lock and has written a row; `failed` when
// its last statement failed.
asio::awaitable<RolledBackOutcome> drop_transaction(ConnectOptions options, bool failed) {
  const auto executor = co_await asio::this_coro::executor;
  auto observer = (co_await Connection::connect(options)).value();
  const Pool pool = (co_await Pool::connect(executor, options, one_conn(600s))).value();
  RolledBackOutcome outcome;
  {
    auto connection = (co_await pool.acquire()).value();
    outcome.pid =
        (co_await query_scalar<std::int32_t>("SELECT pg_backend_pid()").fetch_one(*connection))
            .value();
    const auto created = co_await execute_script(*connection, "CREATE TABLE written (n int)");
    REQUIRE(created);
    const auto begun = co_await begin(*connection);
    REQUIRE(begun);
    const auto written = co_await execute_script(
        *connection, "SELECT pg_advisory_xact_lock(7); INSERT INTO written VALUES (1)");
    REQUIRE(written);
    if (failed) {
      const auto refused = co_await execute_script(*connection, "SELECT 1/0");
      REQUIRE(!refused);
    }
  }
  outcome.size_after = pool.size();
  {
    auto connection = (co_await pool.acquire()).value();
    outcome.clean_after = connection->is_clean();
    outcome.pid_after =
        (co_await query_scalar<std::int32_t>("SELECT pg_backend_pid()").fetch_one(*connection))
            .value();
    outcome.lock_free =
        (co_await query_scalar<bool>("SELECT pg_try_advisory_xact_lock(7)").fetch_one(observer))
            .value();
    outcome.rows =
        (co_await query_scalar<std::int64_t>("SELECT count(*) FROM written").fetch_one(observer))
            .value();
  }
  co_return outcome;
}

struct Stats {
  std::atomic<std::size_t> max_size{0};
  std::atomic<std::size_t> failures{0};
  std::atomic<std::size_t> cycles{0};
  std::atomic<Clock::rep> slowest{0};
};

struct FourThreadsOutcome {
  bool any_thrown = false;
  bool settled = false;
  std::size_t size = 0;
  std::size_t num_idle = 0;
};

asio::awaitable<void> worker(Pool pool, Stats* stats, int cycles) {
  for (int cycle = 0; cycle < cycles; ++cycle) {
    const auto start = Clock::now();
    {
      auto connection = co_await pool.acquire();
      if (!connection) {
        ++stats->failures;
        continue;
      }
      std::size_t size = pool.size();
      std::size_t seen = stats->max_size.load();
      while (size > seen && !stats->max_size.compare_exchange_weak(seen, size)) {
      }
      auto pid =
          co_await query_scalar<std::int32_t>("SELECT pg_backend_pid()").fetch_one(**connection);
      if (!pid) {
        ++stats->failures;
      }
    }
    const Clock::rep took = (Clock::now() - start).count();
    Clock::rep slowest = stats->slowest.load();
    while (took > slowest && !stats->slowest.compare_exchange_weak(slowest, took)) {
    }
    ++stats->cycles;
  }
}

asio::awaitable<FourThreadsOutcome> four_threads(std::string url, Stats* stats) {
  const auto executor = co_await asio::this_coro::executor;
  const Pool pool = (co_await build(executor, std::move(url))).value();
  constexpr int WORKERS = 40;
  constexpr int CYCLES = 10;
  using Op = decltype(asio::co_spawn(executor, worker(pool, stats, CYCLES), asio::deferred));
  std::vector<Op> workers;
  workers.reserve(WORKERS);
  for (int i = 0; i < WORKERS; ++i) {
    workers.push_back(asio::co_spawn(executor, worker(pool, stats, CYCLES), asio::deferred));
  }
  auto [order, thrown] = co_await asio::experimental::make_parallel_group(std::move(workers))
                             .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
  FourThreadsOutcome outcome;
  outcome.any_thrown = std::ranges::any_of(thrown, [](const auto& error) { return bool(error); });
  outcome.settled = co_await settled(pool);
  outcome.size = pool.size();
  outcome.num_idle = pool.num_idle();
  co_return outcome;
}

asio::awaitable<void> waiter(Pool pool, int index, std::vector<int>* order) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (connection) {
    order->push_back(index);
  }
}

asio::awaitable<std::vector<int>> serve_three(ConnectOptions options) {
  const auto executor = co_await asio::this_coro::executor;
  PoolOptions pool_options;
  pool_options.max_connections = 1;
  const Pool pool = (co_await Pool::connect(executor, std::move(options), pool_options)).value();
  std::vector<int> order;
  {
    auto held = (co_await pool.acquire()).value();
    for (int index = 0; index < 3; ++index) {
      asio::co_spawn(executor, waiter(pool, index, &order), asio::detached);
      co_await sleep_for(50ms);
    }
  }
  const auto deadline = Clock::now() + 5s;
  while (order.size() < 3 && Clock::now() < deadline) {
    co_await sleep_for(5ms);
  }
  co_return order;
}

// Waits up to 5 s for the pool to have no connection left.
asio::awaitable<bool> emptied(Pool pool) {
  const auto deadline = Clock::now() + 5s;
  while (pool.size() != 0) {
    if (Clock::now() > deadline) {
      co_return false;
    }
    co_await sleep_for(5ms);
  }
  co_return true;
}

struct ReturnOutcome {
  bool clean_before_drop = false;
  bool emptied = false;
  std::size_t num_idle = 0;
};

// A connection whose server session ends while it is held, then returned clean, or inside a
// transaction.
asio::awaitable<ReturnOutcome> return_killed(ConnectOptions options, bool in_transaction) {
  const auto executor = co_await asio::this_coro::executor;
  auto killer = (co_await Connection::connect(options)).value();
  const Pool pool = (co_await Pool::connect(executor, options, one_conn(600s))).value();
  ReturnOutcome outcome;
  {
    auto connection = (co_await pool.acquire()).value();
    const auto pid =
        (co_await query_scalar<std::int32_t>("SELECT pg_backend_pid()").fetch_one(*connection))
            .value();
    if (in_transaction) {
      const auto begun = co_await begin(*connection);
      REQUIRE(begun);
    }
    auto killed = co_await query("SELECT pg_terminate_backend($1, 5000)").bind(pid).execute(killer);
    REQUIRE(killed);
    outcome.clean_before_drop = connection->is_clean();
  }
  outcome.emptied = co_await emptied(pool);
  outcome.num_idle = pool.num_idle();
  co_return outcome;
}

enum class Expiry : std::uint8_t { IdleTimeout, MaxLifetime };

// The pool's one idle connection, left to the reaper.
asio::awaitable<bool> reaped(ConnectOptions options, Expiry expiry) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  PoolOptions pool_options;
  if (expiry == Expiry::IdleTimeout) {
    pool_options.idle_timeout = 100ms;
    pool_options.max_lifetime = std::nullopt;
  } else {
    pool_options.idle_timeout = std::nullopt;
    pool_options.max_lifetime = 100ms;
  }
  const Pool pool = (co_await Pool::connect(executor, std::move(options), pool_options)).value();
  REQUIRE(pool.size() == 1);
  co_return co_await emptied(pool);
}

// A TCP relay to the test server that can hold back what the server sends: to the client, a
// server that has stopped answering, whether or not the server runs in a container of its own.
struct Relay {
  explicit Relay(const asio::any_io_executor& executor)
      : acceptor(executor, {asio::ip::make_address("127.0.0.1"), 0}),
        release(executor, asio::steady_timer::time_point::max()) {}

  // Ends every session and stops accepting.
  void close() {
    closed = true;
    release.cancel();
    boost::system::error_code ignored;
    std::ignore = acceptor.close(ignored);
    for (const auto& socket : sockets) {
      std::ignore = socket->close(ignored);
    }
  }

  asio::ip::tcp::acceptor acceptor;
  // Waited on while `stalled`; it never expires, and `close` cancels the waits.
  asio::steady_timer release;
  std::vector<std::shared_ptr<asio::ip::tcp::socket>> sockets;
  bool stalled = false;
  bool closed = false;
};

// Closes the relay when the test's coroutine ends, however it ends, so that the context runs out
// of work.
struct RelayGuard {
  explicit RelayGuard(std::shared_ptr<Relay> relay) : relay(std::move(relay)) {}
  RelayGuard(const RelayGuard&) = delete;
  RelayGuard& operator=(const RelayGuard&) = delete;
  RelayGuard(RelayGuard&&) = delete;
  RelayGuard& operator=(RelayGuard&&) = delete;
  // Only cancelling the timer can throw, and in a test that ends the run.
  // NOLINTNEXTLINE(bugprone-exception-escape)
  ~RelayGuard() { relay->close(); }

  std::shared_ptr<Relay> relay;
};

// Copies `from` to `to` until either ends. From the server, nothing is passed on while the relay
// is stalled.
asio::awaitable<void> pump(std::shared_ptr<Relay> relay,
                           std::shared_ptr<asio::ip::tcp::socket> from,
                           std::shared_ptr<asio::ip::tcp::socket> to, bool from_server) {
  // clang-tidy's analyzer reads the first await of an awaitable as a call through an uninitialised
  // pointer. Awaiting the executor first, which completes at once, keeps it from that path; the
  // analyzer does not model the frame of that await either.
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await asio::this_coro::executor;
  std::array<char, 8192> buffer{};
  boost::system::error_code ignored;
  while (true) {
    auto [read_error, size] =
        co_await from->async_read_some(asio::buffer(buffer), asio::as_tuple(asio::use_awaitable));
    if (read_error) {
      std::ignore = to->close(ignored);
      co_return;
    }
    while (from_server && relay->stalled && !relay->closed) {
      auto [released] = co_await relay->release.async_wait(asio::as_tuple(asio::use_awaitable));
      std::ignore = released;
    }
    if (relay->closed) {
      co_return;
    }
    auto [write_error, written] = co_await asio::async_write(*to, asio::buffer(buffer.data(), size),
                                                             asio::as_tuple(asio::use_awaitable));
    if (write_error) {
      std::ignore = from->close(ignored);
      co_return;
    }
  }
}

// Accepts each client and joins it to a new connection to `server`.
asio::awaitable<void> serve(std::shared_ptr<Relay> relay, ConnectOptions server) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  asio::ip::tcp::resolver resolver(executor);
  while (true) {
    auto client = std::make_shared<asio::ip::tcp::socket>(executor);
    auto [accept_error] =
        co_await relay->acceptor.async_accept(*client, asio::as_tuple(asio::use_awaitable));
    if (accept_error) {
      co_return;
    }
    auto [resolve_error, endpoints] = co_await resolver.async_resolve(
        server.host, std::to_string(server.port), asio::as_tuple(asio::use_awaitable));
    if (resolve_error || relay->closed) {
      co_return;
    }
    auto upstream = std::make_shared<asio::ip::tcp::socket>(executor);
    auto [connect_error, endpoint] =
        co_await asio::async_connect(*upstream, endpoints, asio::as_tuple(asio::use_awaitable));
    if (relay->closed) {
      co_return;
    }
    if (connect_error) {
      continue;
    }
    relay->sockets.push_back(client);
    relay->sockets.push_back(upstream);
    asio::co_spawn(executor, pump(relay, client, upstream, false), asio::detached);
    asio::co_spawn(executor, pump(relay, upstream, client, true), asio::detached);
  }
}

struct CancelOutcome {
  bool thrown = false;
  std::expected<void, Error> acquired;
  std::size_t size_before = 0;
  std::size_t size_after = 0;
};

// The pool's one idle connection, reached through a relay that then holds back what the server
// sends, acquired with a ping that cannot be answered before `acquire_timeout`.
asio::awaitable<CancelOutcome> ping_stalled(ConnectOptions server) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  REQUIRE(!server.host.starts_with('/'));
  const RelayGuard guard{std::make_shared<Relay>(executor)};
  asio::co_spawn(executor, serve(guard.relay, server), asio::detached);
  ConnectOptions options = server;
  options.host = "127.0.0.1";
  options.port = guard.relay->acceptor.local_endpoint().port();
  PoolOptions pool_options;
  pool_options.max_connections = 1;
  pool_options.acquire_timeout = 300ms;
  const Pool pool = (co_await Pool::connect(executor, std::move(options), pool_options)).value();
  std::ignore = co_await backend_pid(pool);
  const bool parked = co_await settled(pool);
  REQUIRE(parked);
  CancelOutcome outcome;
  outcome.size_before = pool.size();
  guard.relay->stalled = true;
  auto [thrown, acquired] =
      co_await asio::co_spawn(executor, pool.acquire(), asio::as_tuple(asio::use_awaitable));
  outcome.thrown = static_cast<bool>(thrown);
  if (!thrown && !acquired) {
    outcome.acquired = std::unexpected(std::move(acquired.error()));
  }
  outcome.size_after = pool.size();
  co_return outcome;
}

// An acquire waiting on a full pool, cancelled by its caller.
asio::awaitable<CancelOutcome> cancel_waiting(ConnectOptions options) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  PoolOptions pool_options;
  pool_options.max_connections = 1;
  const Pool pool = (co_await Pool::connect(executor, std::move(options), pool_options)).value();
  auto held = (co_await pool.acquire()).value();
  CancelOutcome outcome;
  outcome.size_before = pool.size();
  auto [thrown, acquired] = co_await asio::co_spawn(
      executor, pool.acquire(), asio::cancel_after(50ms, asio::as_tuple(asio::use_awaitable)));
  outcome.thrown = static_cast<bool>(thrown);
  if (!thrown && !acquired) {
    outcome.acquired = std::unexpected(std::move(acquired.error()));
  }
  outcome.size_after = pool.size();
  co_return outcome;
}

// `Pool::connect` to a listener that never answers.
asio::awaitable<CancelOutcome> connect_silent() {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  asio::ip::tcp::acceptor silent(executor, {asio::ip::make_address("127.0.0.1"), 0});
  ConnectOptions options;
  options.host = "127.0.0.1";
  options.port = silent.local_endpoint().port();
  options.username = "nobody";
  PoolOptions pool_options;
  pool_options.acquire_timeout = 200ms;
  auto [thrown, pool] =
      co_await asio::co_spawn(executor, Pool::connect(executor, options, pool_options),
                              asio::as_tuple(asio::use_awaitable));
  CancelOutcome outcome;
  outcome.thrown = static_cast<bool>(thrown);
  if (!thrown && !pool) {
    outcome.acquired = std::unexpected(std::move(pool.error()));
  }
  co_return outcome;
}

} // namespace

TEST_CASE("pool::build_from_options", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  const auto outcome = run(io, built_from_options(database.options()));
  REQUIRE(outcome.row);
  CHECK(outcome.row->get<std::int32_t>(0).value() == 1);
  CHECK(outcome.size == 1);
  CHECK(outcome.num_idle == 1);
}

TEST_CASE("pool::hot_connection_not_pinged", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  // Threshold far above the test's pace: the connection is always hot.
  const auto outcome = run(io, kill_idle(database.options(), 600s, 0ms));
  REQUIRE(outcome.settled);
  // No ping saves this query: the death surfaces on the query itself.
  CHECK(!outcome.after_kill);
}

TEST_CASE("pool::stale_idle_connection_replaced", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  // The connection sits past the threshold, so the next acquire pings it.
  const auto outcome = run(io, kill_idle(database.options(), 100ms, 200ms));
  REQUIRE(outcome.settled);
  REQUIRE(outcome.after_kill);
  CHECK(outcome.after_kill->get<std::int32_t>(0) == 1);
  CHECK(outcome.pid_after != outcome.pid);
}

TEST_CASE("pool::acquire_timeout", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  const auto outcome = run(io, second_acquire(database.options()));
  REQUIRE(!outcome.second);
  CHECK(outcome.second.error().kind == ErrorKind::PoolTimedOut);
  CHECK(to_string(outcome.second.error()) == "pool timed out while waiting for an open connection");
  CHECK(outcome.took >= 200ms);
  CHECK(outcome.took < 1s);
}

TEST_CASE("pool::dirty_not_returned", "[db]") {
  const TestDatabase database;
  const auto dirt =
      GENERATE(Dirt::CancelledQuery, Dirt::CancelledInTransaction, Dirt::UnreadResult);
  CAPTURE(static_cast<int>(dirt));
  asio::io_context io;
  const auto outcome = run(io, drop_dirty(database.options(), dirt));
  CHECK(!outcome.clean_before_drop);
  CHECK(outcome.size_before == 1);
  CHECK(outcome.size_after == 0);
  CHECK(outcome.pid_after != outcome.pid);
}

TEST_CASE("pool::dropped_transaction_rolled_back", "[db]") {
  const TestDatabase database;
  const bool failed = GENERATE(false, true);
  CAPTURE(failed);
  asio::io_context io;
  const auto outcome = run(io, drop_transaction(database.options(), failed));
  CHECK(outcome.size_after == 1);
  CHECK(outcome.pid_after == outcome.pid);
  CHECK(outcome.clean_after);
  CHECK(outcome.lock_free);
  CHECK(outcome.rows == 0);
}

TEST_CASE("pool::four_threads", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  Stats stats;
  auto done = asio::co_spawn(io, four_threads(database.url(), &stats), asio::use_future);
  {
    std::vector<std::thread> threads;
    threads.reserve(4);
    for (int i = 0; i < 4; ++i) {
      threads.emplace_back([&io] { io.run(); });
    }
    for (std::thread& thread : threads) {
      thread.join();
    }
  }
  const auto outcome = done.get();
  CHECK(!outcome.any_thrown);
  CHECK(stats.cycles == 400);
  CHECK(stats.failures == 0);
  CHECK(stats.max_size <= 20);
  CHECK(Clock::duration(stats.slowest.load()) < 30s);
  CHECK(outcome.settled);
  CHECK(outcome.num_idle == outcome.size);
}

TEST_CASE("pool::fifo", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  const auto order = run(io, serve_three(database.options()));
  CHECK(order == std::vector<int>{0, 1, 2});
}

TEST_CASE("pool::release_ping_discards_dead", "[db]") {
  const TestDatabase database;
  const bool in_transaction = GENERATE(false, true);
  CAPTURE(in_transaction);
  asio::io_context io;
  const auto outcome = run(io, return_killed(database.options(), in_transaction));
  // libpq has not seen the session end; the ping on return finds it, or the rollback before it.
  CHECK(outcome.clean_before_drop == !in_transaction);
  CHECK(outcome.emptied);
  CHECK(outcome.num_idle == 0);
}

TEST_CASE("pool::idle_reaped", "[db]") {
  const TestDatabase database;
  const auto expiry = GENERATE(Expiry::IdleTimeout, Expiry::MaxLifetime);
  CAPTURE(static_cast<int>(expiry));
  asio::io_context io;
  CHECK(run(io, reaped(database.options(), expiry)));
}

TEST_CASE("pool::timeout_during_idle_ping", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  const auto outcome = run(io, ping_stalled(database.options()));
  REQUIRE(!outcome.thrown);
  REQUIRE(!outcome.acquired);
  CHECK(outcome.acquired.error().kind == ErrorKind::PoolTimedOut);
  CHECK(to_string(outcome.acquired.error()) ==
        "pool timed out while waiting for an open connection");
  // The connection whose ping was abandoned is closed.
  CHECK(outcome.size_before == 1);
  CHECK(outcome.size_after == 0);
}

TEST_CASE("pool::caller_cancelled_acquire", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  const auto outcome = run(io, cancel_waiting(database.options()));
  REQUIRE(!outcome.thrown);
  REQUIRE(!outcome.acquired);
  CHECK(outcome.acquired.error().kind == ErrorKind::Io);
  CHECK(to_string(outcome.acquired.error()) == to_string(detail::cancelled_error()));
  CHECK(outcome.size_after == outcome.size_before);
}

TEST_CASE("pool::connect_timeout") {
  asio::io_context io;
  const auto outcome = run(io, connect_silent());
  REQUIRE(!outcome.thrown);
  REQUIRE(!outcome.acquired);
  CHECK(outcome.acquired.error().kind == ErrorKind::PoolTimedOut);
}
