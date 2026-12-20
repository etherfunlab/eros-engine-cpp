// SPDX-License-Identifier: MIT
#include "eros/store/repo/session_archive.hpp"

#include "eros/store/connection.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace session_archive = eros::store::repo::session_archive;
using eros::store::Pool;
using eros::store::testing::id;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

asio::awaitable<bool> live(Pool pool, std::string_view session) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto answer = co_await session_archive::is_live(pool, id(session));
  REQUIRE(answer.has_value());
  co_return *answer;
}

asio::awaitable<void> lives(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  constexpr std::string_view d1 = "00000000-0000-0000-0000-0000000000d1";
  constexpr std::string_view d2 = "00000000-0000-0000-0000-0000000000d2";
  const bool d1_live = co_await live(pool, d1);
  CHECK(d1_live);
  const bool unknown = co_await live(pool, "00000000-0000-0000-0000-0000000000d9");
  CHECK_FALSE(unknown);

  // The lock holds the row `FOR SHARE` until the transaction ends.
  auto connection = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*connection);
  REQUIRE(begun.has_value());
  const auto locked = co_await session_archive::lock_live_session(*connection, id(d1));
  REQUIRE(locked.has_value());
  CHECK(*locked);
  const auto held = co_await scalar<std::int64_t>(
      pool, "SELECT count(*) FROM pg_locks l JOIN pg_class c ON c.oid = l.relation "
            "WHERE c.relname = 'chat_sessions' AND l.mode = 'RowShareLock'");
  CHECK(held == 1);
  const auto committed = co_await eros::store::commit(*connection);
  REQUIRE(committed.has_value());
  const auto released = co_await scalar<std::int64_t>(
      pool, "SELECT count(*) FROM pg_locks l JOIN pg_class c ON c.oid = l.relation "
            "WHERE c.relname = 'chat_sessions' AND l.mode = 'RowShareLock'");
  CHECK(released == 0);

  co_await run_script(pool, "UPDATE engine.chat_sessions SET archived = true WHERE id = "
                            "'00000000-0000-0000-0000-0000000000d1'");
  const bool archived = co_await live(pool, d1);
  CHECK_FALSE(archived);
  const auto begun_again = co_await eros::store::begin(*connection);
  REQUIRE(begun_again.has_value());
  const auto not_locked = co_await session_archive::lock_live_session(*connection, id(d1));
  REQUIRE(not_locked.has_value());
  CHECK_FALSE(*not_locked);
  const auto committed_again = co_await eros::store::commit(*connection);
  REQUIRE(committed_again.has_value());

  const bool d2_live = co_await live(pool, d2);
  CHECK(d2_live);
  co_await run_script(pool, "INSERT INTO engine.user_erasures (user_id, erased_at) VALUES "
                            "('00000000-0000-0000-0000-0000000000c1', now())");
  const bool erased = co_await live(pool, d2);
  CHECK_FALSE(erased);
}

} // namespace

TEST_CASE("repo_session_archive::is_live_and_lock", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, lives(database.url()));
}
