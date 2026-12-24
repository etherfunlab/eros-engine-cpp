// SPDX-License-Identifier: MIT
#include "eros/store/migrate.hpp"

#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/migrations.hpp"
#include "eros/store/options.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

using namespace eros::store;
using eros::store::testing::run;
using eros::store::testing::TestDatabase;
namespace asio = boost::asio;

namespace {

using Bookkeeping = std::vector<std::tuple<std::int64_t, std::vector<std::uint8_t>>>;

const Migration& baseline() {
  const std::span<const Migration> all = embedded_migrations();
  const auto it = std::ranges::find(all, 0, &Migration::version);
  REQUIRE(it != all.end());
  return *it;
}

std::vector<std::uint8_t> baseline_checksum() {
  return {baseline().checksum.begin(), baseline().checksum.end()};
}

// Upstream's `0000_baseline.sql`, `BASELINE_SQL`.
std::string baseline_sql() { return std::string(baseline().sql); }

std::vector<std::int64_t> all_versions() {
  return {
      0, 78, 79, 80, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 91, 92, 93, 94, 95, 96, 97, 98,
  };
}

asio::awaitable<Pool> pool_for(std::string url) {
  const auto executor = co_await asio::this_coro::executor;
  auto pool = co_await build(executor, std::move(url));
  if (!pool) {
    FAIL(to_string(pool.error()));
  }
  co_return std::move(*pool);
}

asio::awaitable<PoolConnection> acquire(Pool pool) {
  auto connection = co_await pool.acquire();
  if (!connection) {
    FAIL(to_string(connection.error()));
  }
  co_return std::move(*connection);
}

// `sqlx::raw_sql(sql).execute(pool)`.
asio::awaitable<void> raw_sql(Pool pool, std::string sql) {
  auto connection = co_await acquire(pool);
  auto done = co_await execute_script(*connection, std::move(sql));
  if (!done) {
    FAIL(to_string(done.error()));
  }
}

template <class T> asio::awaitable<T> scalar(Pool pool, std::string sql) {
  auto connection = co_await acquire(pool);
  auto value = co_await query_scalar<T>(std::move(sql)).fetch_one(*connection);
  if (!value) {
    FAIL(to_string(value.error()));
  }
  co_return std::move(*value);
}

// `_sqlx_migrations` as sqlx 0.8 creates it; the stub stands in for the table sqlx would have made
// before running v2.3.1's migrations.
asio::awaitable<void> stub_bookkeeping(Pool pool) {
  co_await raw_sql(pool, "CREATE TABLE public._sqlx_migrations (version BIGINT PRIMARY KEY, "
                         "description TEXT NOT NULL, installed_on TIMESTAMPTZ NOT NULL DEFAULT "
                         "now(), success BOOLEAN NOT NULL, checksum BYTEA NOT NULL, "
                         "execution_time BIGINT NOT NULL)");
}

// Dummy history rows `0..=upto` (row 0 standing in for the old `0000_schema.sql`, whose checksum
// differs from the baseline's).
asio::awaitable<void> fake_history(Pool pool, std::int64_t upto) {
  auto connection = co_await acquire(pool);
  auto done = co_await query("INSERT INTO _sqlx_migrations (version, description, success, "
                             "checksum, execution_time) SELECT v, 'legacy', true, "
                             "'\\xdead'::bytea, 0 FROM generate_series(0, $1) v")
                  .bind(upto)
                  .execute(*connection);
  if (!done) {
    FAIL(to_string(done.error()));
  }
}

// A database that lived through v2.3.1: its schema (the baseline body is exactly that) plus
// bookkeeping rows 0..=77.
asio::awaitable<void> fabricate_v2_3_1(Pool pool) {
  co_await stub_bookkeeping(pool);
  co_await raw_sql(pool, baseline_sql());
  co_await fake_history(pool, 77);
}

asio::awaitable<Bookkeeping> bookkeeping(Pool pool) {
  auto connection = co_await acquire(pool);
  auto rows = co_await query_as<std::tuple<std::int64_t, std::vector<std::uint8_t>>>(
                  "SELECT version, checksum FROM _sqlx_migrations ORDER BY version")
                  .fetch_all(*connection);
  if (!rows) {
    FAIL(to_string(rows.error()));
  }
  co_return std::move(*rows);
}

std::vector<std::int64_t> versions(const Bookkeeping& rows) {
  std::vector<std::int64_t> out;
  for (const auto& row : rows) {
    out.push_back(std::get<0>(row));
  }
  return out;
}

void require_ok(const std::expected<void, MigrateFailure>& done) {
  if (!done) {
    FAIL(to_string(done.error()));
  }
}

const char* const SEED_PHRASES =
    "SELECT jsonb_array_length(payload) FROM engine.error_handling_config WHERE kind = "
    "'chat_stream_failure_fallback_phrases'";

// The lines `migrate` logs, as target and message.
using Logged = std::vector<std::pair<std::string, std::string>>;

MigrateLog collect(Logged* lines) {
  return [lines](std::string_view target, std::string_view message) {
    lines->emplace_back(target, message);
  };
}

asio::awaitable<void> upgrade_from_v2_3_1(std::string url) {
  const Pool pool = co_await pool_for(std::move(url));
  co_await fabricate_v2_3_1(pool);
  Logged logged;
  require_ok(co_await migrate(pool, collect(&logged)));
  // Upstream's `tracing::info!(folded, ...)`: the 78 rows 0 to 77, then the baseline row.
  CHECK(logged == Logged{{"eros_engine_store::migrate",
                          "migration history folded onto the baseline folded=78"}});

  const Bookkeeping rows = co_await bookkeeping(pool);
  CHECK(versions(rows) == all_versions());
  REQUIRE(!rows.empty());
  CHECK(std::get<1>(rows[0]) == baseline_checksum());

  // 0081's rename reached the fabricated database.
  const bool renamed =
      co_await scalar<bool>(pool, "SELECT to_regclass('engine.human_insights_events') IS NOT NULL");
  CHECK(renamed);
  const std::int32_t phrases = co_await scalar<std::int32_t>(pool, SEED_PHRASES);
  CHECK(phrases == 10);
}

asio::awaitable<void> fresh_database(std::string url) {
  const Pool pool = co_await pool_for(std::move(url));
  require_ok(co_await migrate(pool));
  const Bookkeeping rows = co_await bookkeeping(pool);
  CHECK(versions(rows) == all_versions());
  const std::int32_t phrases = co_await scalar<std::int32_t>(pool, SEED_PHRASES);
  CHECK(phrases == 10);
}

asio::awaitable<void> pre_v2_3_1_refused(std::string url) {
  const Pool pool = co_await pool_for(std::move(url));
  co_await stub_bookkeeping(pool);
  co_await fake_history(pool, 60);
  const auto done = co_await migrate(pool);
  REQUIRE(!done);
  CHECK(done.error().kind == MigrateFailure::Kind::PredatesBaseline);
  CHECK(to_string(done.error()).contains("v2.3.1"));
  const Bookkeeping rows = co_await bookkeeping(pool);
  CHECK(rows.size() == 61);
}

asio::awaitable<void> dirty_folded_row_refused(std::string url) {
  const Pool pool = co_await pool_for(std::move(url));
  co_await fabricate_v2_3_1(pool);
  co_await raw_sql(pool, "UPDATE _sqlx_migrations SET success = false WHERE version = 50");
  const auto done = co_await migrate(pool);
  REQUIRE(!done);
  CHECK(done.error().kind == MigrateFailure::Kind::DirtyHistory);
  CHECK(done.error().version == 50);
  CHECK(to_string(done.error()).contains("version 50"));
  const Bookkeeping rows = co_await bookkeeping(pool);
  CHECK(rows.size() == 78);
}

asio::awaitable<void> idempotent_after_collapse(std::string url) {
  const Pool pool = co_await pool_for(std::move(url));
  co_await fabricate_v2_3_1(pool);
  require_ok(co_await migrate(pool));
  const Bookkeeping first = co_await bookkeeping(pool);
  Logged logged;
  require_ok(co_await migrate(pool, collect(&logged)));
  const Bookkeeping second = co_await bookkeeping(pool);
  CHECK(first == second);
  CHECK(logged.empty());
}

asio::awaitable<void> baseline_guard(std::string url) {
  const Pool pool = co_await pool_for(std::move(url));
  require_ok(co_await migrate(pool));
  auto connection = co_await acquire(pool);
  const auto done = co_await execute_script(*connection, baseline_sql());
  REQUIRE(!done);
  CHECK(to_string(done.error()).contains("eros-engine migrate"));
}

asio::awaitable<void> foreign_keys_indexed(std::string url) {
  const Pool pool = co_await pool_for(std::move(url));
  require_ok(co_await migrate(pool));
  auto connection = co_await acquire(pool);
  const auto unindexed =
      co_await query_scalar<std::string>("SELECT t.relname || '.' || c.conname "
                                         "FROM pg_constraint c "
                                         "JOIN pg_class t ON t.oid = c.conrelid "
                                         "JOIN pg_namespace n ON n.oid = t.relnamespace "
                                         "WHERE c.contype = 'f' "
                                         "AND n.nspname = 'engine' "
                                         "AND NOT EXISTS ( "
                                         "SELECT 1 "
                                         "FROM pg_index i "
                                         "WHERE i.indrelid = c.conrelid "
                                         "AND i.indisvalid "
                                         "AND (i.indpred IS NULL "
                                         "OR (cardinality(c.conkey) = 1 "
                                         "AND pg_get_expr(i.indpred, i.indrelid) = "
                                         "'(' || (SELECT quote_ident(attname) "
                                         "FROM pg_attribute "
                                         "WHERE attrelid = c.conrelid "
                                         "AND attnum = c.conkey[1]) "
                                         "|| ' IS NOT NULL)')) "
                                         "AND i.indnkeyatts >= cardinality(c.conkey) "
                                         "AND NOT EXISTS ( "
                                         "SELECT 1 "
                                         "FROM unnest(c.conkey) WITH ORDINALITY AS k(attnum, pos) "
                                         "WHERE i.indkey[k.pos - 1] IS DISTINCT FROM k.attnum)) "
                                         "ORDER BY 1")
          .fetch_all(*connection);
  REQUIRE(unindexed);
  CHECK(*unindexed == std::vector<std::string>{});
}

asio::awaitable<std::expected<void, MigrateFailure>> migrate_on_new_pool(std::string url) {
  const Pool pool = co_await pool_for(std::move(url));
  co_return co_await migrate(pool);
}

asio::awaitable<std::int64_t> count_rows(std::string url) {
  const Pool pool = co_await pool_for(std::move(url));
  co_return co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM _sqlx_migrations");
}

asio::awaitable<void> modified_file(std::string url) {
  const Pool pool = co_await pool_for(std::move(url));
  require_ok(co_await migrate(pool));
  co_await raw_sql(pool, "UPDATE _sqlx_migrations SET checksum = '\\x00' WHERE version = 98");
  const auto done = co_await migrate(pool);
  REQUIRE(!done);
  CHECK(done.error().kind == MigrateFailure::Kind::Migrate);
  CHECK(done.error().migrate_error == MigrateErrorKind::VersionMismatch);
  CHECK(done.error().version == 98);
  CHECK(to_string(done.error()) == "migration 98 was previously applied but has been modified");
  CHECK(error_chain(done.error()) ==
        std::vector<std::string>{"migration 98 was previously applied but has been modified"});
}

asio::awaitable<void> execution_time(std::string url) {
  const Pool pool = co_await pool_for(std::move(url));
  require_ok(co_await migrate(pool));
  const auto rows = co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM _sqlx_migrations");
  CHECK(rows == 22);
  const auto unmeasured = co_await scalar<std::int64_t>(
      pool, "SELECT count(*) FROM _sqlx_migrations WHERE execution_time <= 0");
  CHECK(unmeasured == 0);
}

// Whether a session outside the pool can take sqlx's migration lock within about 2 s; it lets go
// of it at once. A closed connection's backend holds its locks until it has exited, which the
// server does after the client has gone, so the lock is tried again until then.
asio::awaitable<bool> lock_is_free(ConnectOptions options) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const std::int64_t id = sqlx_lock_id(options.database.value_or(std::string{}));
  auto connection = co_await Connection::connect(std::move(options));
  if (!connection) {
    FAIL(to_string(connection.error()));
  }
  constexpr std::chrono::milliseconds pause{50};
  for (int attempt = 0; attempt < 40; ++attempt) {
    auto locked = co_await query_scalar<bool>("SELECT pg_try_advisory_lock($1)")
                      .bind(id)
                      .fetch_one(*connection);
    if (!locked) {
      FAIL(to_string(locked.error()));
    }
    if (*locked) {
      auto unlocked = co_await query_scalar<bool>("SELECT pg_advisory_unlock($1)")
                          .bind(id)
                          .fetch_one(*connection);
      REQUIRE(unlocked == true);
      co_return true;
    }
    asio::steady_timer timer(executor, pause);
    co_await timer.async_wait(asio::use_awaitable);
  }
  co_return false;
}

// Closes `holder` after `delay`.
asio::awaitable<void> close_after(std::shared_ptr<Connection> holder,
                                  std::chrono::milliseconds delay) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  asio::steady_timer timer(executor, delay);
  co_await timer.async_wait(asio::use_awaitable);
  holder->close();
}

// A session that holds the migration lock until a moment after `lock_is_free` starts, as the
// backend of a connection just closed holds it until it has exited.
asio::awaitable<void> lock_held_briefly(ConnectOptions options) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const std::string database_name = options.database.value_or(std::string{});
  auto holder = std::make_shared<Connection>((co_await Connection::connect(options)).value());
  const auto locked = co_await query_scalar<bool>("SELECT pg_try_advisory_lock($1)")
                          .bind(sqlx_lock_id(database_name))
                          .fetch_one(*holder);
  REQUIRE(locked == true);
  asio::co_spawn(executor, close_after(holder, std::chrono::milliseconds{300}), asio::detached);
  const bool free = co_await lock_is_free(std::move(options));
  CHECK(free);
}

// sqlx's `Migrator::run` stops at the error without `unlock`, and its connection goes back to the
// pool still holding the session lock. The port closes that connection instead.
asio::awaitable<void> refused_run_releases_lock(std::string url, ConnectOptions options) {
  const Pool pool = co_await pool_for(std::move(url));
  require_ok(co_await migrate(pool));
  co_await raw_sql(pool, "UPDATE _sqlx_migrations SET checksum = '\\x00' WHERE version = 98");
  const auto refused = co_await migrate(pool);
  REQUIRE(!refused);
  CHECK(refused.error().migrate_error == MigrateErrorKind::VersionMismatch);
  const bool free = co_await lock_is_free(options);
  CHECK(free);
  const auto again = co_await migrate(pool);
  REQUIRE(!again);
  CHECK(again.error().migrate_error == MigrateErrorKind::VersionMismatch);
}

// A migration that fails is rolled back with its bookkeeping row, as sqlx's dropped transaction
// rolls it back, and its connection, inside the failed transaction, never reaches another user.
asio::awaitable<void> failing_migration(std::string url, ConnectOptions options) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await pool_for(std::move(url));
  co_await raw_sql(pool, "CREATE SCHEMA engine; CREATE TABLE engine.chat_messages (id int)");
  const auto done = co_await migrate(pool);
  REQUIRE(!done);
  CHECK(done.error().kind == MigrateFailure::Kind::Migrate);
  CHECK(done.error().migrate_error == MigrateErrorKind::ExecuteMigration);
  CHECK(done.error().version == 0);
  const std::string guard = "existing database: run migrations through eros-engine migrate "
                            "(eros_engine_store::migrate), not raw sqlx against this directory";
  CHECK(error_chain(done.error()) ==
        std::vector<std::string>{"while executing migration 0: error returned from database: " +
                                     guard,
                                 "error returned from database: " + guard, guard});
  const auto rows = co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM _sqlx_migrations");
  CHECK(rows == 0);
  const bool free = co_await lock_is_free(options);
  CHECK(free);
}

MigrateFailure migrate_error(MigrateErrorKind kind, std::int64_t version,
                             std::optional<Error> source = std::nullopt) {
  return MigrateFailure{
      .kind = MigrateFailure::Kind::Migrate,
      .migrate_error = kind,
      .version = version,
      .source = std::move(source),
  };
}

void check_display(const MigrateFailure& failure, const std::vector<std::string>& chain) {
  INFO(chain.front());
  CHECK(to_string(failure) == chain.front());
  CHECK(error_chain(failure) == chain);
}

} // namespace

TEST_CASE("migrate::lock_id") {
  // sqlx-postgres 0.8.6's `generate_lock_id`, run with crc 3.4.0.
  CHECK(sqlx_lock_id("postgres") == 368907709894077238);
  CHECK(sqlx_lock_id("eros") == 1406061006155419430);
  CHECK(sqlx_lock_id("") == 0);
}

TEST_CASE("migrate::display") {
  const Error database{.kind = ErrorKind::Database, .message = "boom"};
  const std::vector<std::string> database_chain = {"error returned from database: boom", "boom"};
  using Kind = MigrateFailure::Kind;
  check_display(MigrateFailure{.kind = Kind::PredatesBaseline},
                {
                    "this database predates v2.3.1 (its migration history stops before 0077); "
                    "upgrade to v2.3.1 and run its migrations first",
                });
  check_display(MigrateFailure{.kind = Kind::DirtyHistory, .version = 50},
                {
                    "migration version 50 is recorded as failed; repair the database's "
                    "migration history before upgrading across the baseline",
                });
  check_display(MigrateFailure{.kind = Kind::Sql, .source = database}, database_chain);
  check_display(migrate_error(MigrateErrorKind::Execute, 0, database),
                {
                    "while executing migrations: error returned from database: boom",
                    "error returned from database: boom",
                    "boom",
                });
  check_display(migrate_error(MigrateErrorKind::ExecuteMigration, 81, database),
                {
                    "while executing migration 81: error returned from database: boom",
                    "error returned from database: boom",
                    "boom",
                });
  check_display(migrate_error(MigrateErrorKind::Source, 0,
                              Error{.kind = ErrorKind::InvalidArgument, .message = "no such file"}),
                {"while resolving migrations: no such file", "no such file"});
  check_display(migrate_error(MigrateErrorKind::VersionMissing, 7),
                {"migration 7 was previously applied but is missing in the resolved migrations"});
  check_display(migrate_error(MigrateErrorKind::VersionMismatch, 98),
                {"migration 98 was previously applied but has been modified"});
  check_display(migrate_error(MigrateErrorKind::VersionNotPresent, 5),
                {"migration 5 is not present in the migration source"});
  MigrateFailure too_old = migrate_error(MigrateErrorKind::VersionTooOld, 5);
  too_old.latest = 9;
  check_display(too_old, {"migration 5 is older than the latest applied migration 9"});
  MigrateFailure too_new = migrate_error(MigrateErrorKind::VersionTooNew, 9);
  too_new.latest = 5;
  check_display(too_new, {"migration 9 is newer than the latest applied migration 5"});
  check_display(migrate_error(MigrateErrorKind::ForceNotSupported, 0),
                {"database driver does not support force-dropping a database (Only PostgreSQL)"});
  check_display(migrate_error(MigrateErrorKind::InvalidMixReversibleAndSimple, 0),
                {
                    "cannot mix reversible migrations with simple migrations. All migrations "
                    "should be reversible or simple migrations",
                });
  check_display(
      migrate_error(MigrateErrorKind::Dirty, 3),
      {"migration 3 is partially applied; fix and remove row from `_sqlx_migrations` table"});
}

TEST_CASE("migrate::baseline_carries_no_schema_pinned_vector") {
  const std::string sql = baseline_sql();
  CHECK_FALSE(sql.contains("WITH SCHEMA public"));
  CHECK_FALSE(sql.contains("public.vector"));
}

TEST_CASE("migrate::upgrade_from_v2_3_1_collapses_and_applies_increments", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, upgrade_from_v2_3_1(database.url()));
}

TEST_CASE("migrate::fresh_database_applies_baseline_and_increments", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, fresh_database(database.url()));
}

TEST_CASE("migrate::pre_v2_3_1_history_is_refused_untouched", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, pre_v2_3_1_refused(database.url()));
}

TEST_CASE("migrate::a_dirty_folded_row_is_refused_untouched", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, dirty_folded_row_refused(database.url()));
}

TEST_CASE("migrate::migrate_is_idempotent_after_the_collapse", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, idempotent_after_collapse(database.url()));
}

TEST_CASE("migrate::baseline_guard_aborts_on_an_existing_database", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, baseline_guard(database.url()));
}

TEST_CASE("migrate::every_engine_foreign_key_has_a_leading_index", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, foreign_keys_indexed(database.url()));
}

TEST_CASE("migrate::concurrent_runs", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  auto first = asio::co_spawn(io, migrate_on_new_pool(database.url()), asio::use_future);
  auto second = asio::co_spawn(io, migrate_on_new_pool(database.url()), asio::use_future);
  io.run();
  require_ok(first.get());
  require_ok(second.get());
  CHECK(run(io, count_rows(database.url())) == 22);
}

TEST_CASE("migrate::modified_file_refused", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, modified_file(database.url()));
}

TEST_CASE("migrate::execution_time_recorded", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, execution_time(database.url()));
}

TEST_CASE("migrate::refused_run_releases_session_lock", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, refused_run_releases_lock(database.url(), database.options()));
}

TEST_CASE("migrate::lock_is_free_waits_for_a_late_release", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, lock_held_briefly(database.options()));
}

TEST_CASE("migrate::failing_migration_rolled_back", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, failing_migration(database.url(), database.options()));
}
