// SPDX-License-Identifier: MIT
// Upstream's `migrate.rs` (the collapse), sqlx-core 0.8.6's `Migrator::run` and `MigrateError`,
// and sqlx-postgres 0.8.6's `Migrate for PgConnection`, step for step and with their SQL.
#include "eros/store/migrate.hpp"

#include "connection_internal.hpp"
#include "crc32.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/migrations.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancellation_state.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/this_coro.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace eros::store {

namespace asio = boost::asio;

namespace {

// Upstream's `FLOOR`: history rows `0..=FLOOR` collapse onto the baseline.
constexpr std::int64_t FLOOR = 77;

// sqlx-postgres's statements, with their whitespace.
constexpr std::string_view CREATE_MIGRATIONS_TABLE =
    "\nCREATE TABLE IF NOT EXISTS _sqlx_migrations (\n"
    "    version BIGINT PRIMARY KEY,\n"
    "    description TEXT NOT NULL,\n"
    "    installed_on TIMESTAMPTZ NOT NULL DEFAULT now(),\n"
    "    success BOOLEAN NOT NULL,\n"
    "    checksum BYTEA NOT NULL,\n"
    "    execution_time BIGINT NOT NULL\n"
    ");\n"
    "                ";
constexpr std::string_view INSERT_MIGRATION =
    "\n    INSERT INTO _sqlx_migrations ( version, description, success, checksum, "
    "execution_time )\n"
    "    VALUES ( $1, $2, TRUE, $3, -1 )\n"
    "                ";
constexpr std::string_view UPDATE_EXECUTION_TIME = "\n    UPDATE _sqlx_migrations\n"
                                                   "    SET execution_time = $1\n"
                                                   "    WHERE version = $2\n"
                                                   "                ";

using Failed = std::unexpected<MigrateFailure>;

// `MigrateFailure::Sql(e)`.
Failed sql_failure(Error error) {
  return Failed(MigrateFailure{.kind = MigrateFailure::Kind::Sql, .source = std::move(error)});
}

// `MigrateFailure::Migrate(MigrateError::<kind>(version))`, with the inner error of `Execute` and
// `ExecuteMigration`.
Failed migrate_failure(MigrateErrorKind kind, std::int64_t version,
                       std::optional<Error> source = std::nullopt) {
  return Failed(MigrateFailure{
      .kind = MigrateFailure::Kind::Migrate,
      .migrate_error = kind,
      .version = version,
      .source = std::move(source),
  });
}

// `MigrateError::Execute(e)`, what every `sqlx::Error` in `Migrator::run` becomes through `?`.
Failed execute_failure(Error error) {
  return migrate_failure(MigrateErrorKind::Execute, 0, std::move(error));
}

std::vector<std::uint8_t> bytes(const std::array<std::uint8_t, 48>& checksum) {
  return {checksum.begin(), checksum.end()};
}

// `MIGRATOR.iter().find(|m| m.version == 0).expect(...)`.
const Migration& baseline() {
  const std::span<const Migration> all = embedded_migrations();
  const auto it = std::ranges::find(all, 0, &Migration::version);
  if (it == all.end()) {
    throw std::logic_error("the embedded migrations carry the version-0 baseline");
  }
  return *it;
}

// Whether the coroutine whose `this_coro::cancellation_state` this is has been cancelled. A
// connection's own operations turn a cancellation into their error; the pool's `acquire`
// completes from another strand, and a cancellation that arrives as it completes is recorded only
// here, for Asio to throw at the next `co_await`. Each await after an acquire is guarded by this
// check. Reading the state is itself no such await.
bool cancelled(const asio::cancellation_state& cancellation) {
  return cancellation.cancelled() != asio::cancellation_type::none;
}

// The body of upstream's `collapse` inside its transaction: the number of history rows folded when
// the transaction is to be committed, none when there is nothing to fold.
asio::awaitable<std::expected<std::optional<std::uint64_t>, MigrateFailure>>
fold(Connection* connection) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await asio::this_coro::executor;
  auto locked = co_await query("SELECT pg_advisory_xact_lock(72310000)").execute(*connection);
  if (!locked) {
    co_return sql_failure(std::move(locked.error()));
  }

  auto table_exists =
      co_await query_scalar<bool>("SELECT to_regclass('public._sqlx_migrations') IS NOT NULL")
          .fetch_one(*connection);
  if (!table_exists) {
    co_return sql_failure(std::move(table_exists.error()));
  }
  if (!*table_exists) {
    co_return std::nullopt; // fresh database: the migrator applies the baseline
  }

  auto history =
      co_await query_as<std::tuple<std::optional<bool>, std::int64_t>>(
          "SELECT bool_or(version = $1), count(*) FROM _sqlx_migrations WHERE version <= $1")
          .bind(FLOOR)
          .fetch_one(*connection);
  if (!history) {
    co_return sql_failure(std::move(history.error()));
  }
  const bool floor_applied = std::get<0>(*history).value_or(false);
  const std::int64_t legacy_rows = std::get<1>(*history);

  if (legacy_rows == 0) {
    // Born on the baseline era (or an empty bookkeeping table): nothing to fold; the migrator
    // takes it from here.
    co_return std::nullopt;
  }
  if (legacy_rows == 1) {
    auto row0 = co_await query_scalar<std::vector<std::uint8_t>>(
                    "SELECT checksum FROM _sqlx_migrations WHERE version = 0")
                    .fetch_optional(*connection);
    if (!row0) {
      co_return sql_failure(std::move(row0.error()));
    }
    if (*row0 && std::ranges::equal(**row0, baseline().checksum)) {
      co_return std::nullopt; // already collapsed
    }
  }
  if (!floor_applied) {
    co_return Failed(MigrateFailure{.kind = MigrateFailure::Kind::PredatesBaseline});
  }
  auto dirty = co_await query_scalar<std::int64_t>(
                   "SELECT version FROM _sqlx_migrations WHERE version <= $1 AND NOT success "
                   "ORDER BY version LIMIT 1")
                   .bind(FLOOR)
                   .fetch_optional(*connection);
  if (!dirty) {
    co_return sql_failure(std::move(dirty.error()));
  }
  if (*dirty) {
    co_return Failed(
        MigrateFailure{.kind = MigrateFailure::Kind::DirtyHistory, .version = **dirty});
  }

  auto deleted = co_await query("DELETE FROM _sqlx_migrations WHERE version <= $1")
                     .bind(FLOOR)
                     .execute(*connection);
  if (!deleted) {
    co_return sql_failure(std::move(deleted.error()));
  }
  auto inserted =
      co_await query("INSERT INTO _sqlx_migrations (version, description, installed_on, success, "
                     "checksum, execution_time) VALUES (0, 'baseline', now(), true, $1, 0)")
          .bind(bytes(baseline().checksum))
          .execute(*connection);
  if (!inserted) {
    co_return sql_failure(std::move(inserted.error()));
  }
  co_return *deleted;
}

// Upstream's `collapse`: one transaction under `pg_advisory_xact_lock(72310000)`.
asio::awaitable<std::expected<void, MigrateFailure>> collapse(Pool pool, MigrateLog log) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto cancellation = co_await asio::this_coro::cancellation_state;
  auto acquired = co_await pool.acquire();
  if (!acquired) {
    co_return sql_failure(std::move(acquired.error()));
  }
  if (cancelled(cancellation)) {
    co_return sql_failure(detail::cancelled_error());
  }
  PoolConnection connection = std::move(*acquired);
  auto begun = co_await begin(*connection);
  if (!begun) {
    co_return sql_failure(std::move(begun.error()));
  }
  auto folded = co_await fold(&*connection);
  if (folded && *folded) {
    auto committed = co_await commit(*connection);
    if (!committed) {
      co_return sql_failure(std::move(committed.error()));
    }
    if (log) {
      log("eros_engine_store::migrate",
          std::format("migration history folded onto the baseline folded={}", **folded));
    }
    co_return std::expected<void, MigrateFailure>{};
  }
  // sqlx's dropped `Transaction` queues a `ROLLBACK` that runs before the connection is used
  // again, and its failure reaches no caller. After a failed statement the connection is left in
  // its failed transaction instead, and the pool closes it.
  if (folded || folded.error().kind != MigrateFailure::Kind::Sql) {
    std::ignore = co_await rollback(*connection);
  }
  if (!folded) {
    co_return Failed(std::move(folded.error()));
  }
  co_return std::expected<void, MigrateFailure>{};
}

// `current_database(conn)`, then `query(sql).bind(generate_lock_id(name)).execute(conn)`: the
// body of `lock` and `unlock`.
asio::awaitable<std::expected<void, Error>> advisory(Connection* connection, std::string sql) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await asio::this_coro::executor;
  auto database_name =
      co_await query_scalar<std::string>("SELECT current_database()").fetch_one(*connection);
  if (!database_name) {
    co_return std::unexpected(std::move(database_name.error()));
  }
  auto done =
      co_await query(std::move(sql)).bind(sqlx_lock_id(*database_name)).execute(*connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

// `execute_migration`: the migration's SQL over the simple query protocol, then its bookkeeping
// row, with `execution_time` -1 until the update after it.
asio::awaitable<std::expected<void, MigrateFailure>> execute_migration(Connection* connection,
                                                                       const Migration* migration) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await asio::this_coro::executor;
  auto ran = co_await execute_script(*connection, std::string(migration->sql));
  if (!ran) {
    co_return migrate_failure(MigrateErrorKind::ExecuteMigration, migration->version,
                              std::move(ran.error()));
  }
  auto inserted = co_await query(std::string(INSERT_MIGRATION))
                      .bind(migration->version)
                      .bind(migration->description)
                      .bind(bytes(migration->checksum))
                      .execute(*connection);
  if (!inserted) {
    co_return execute_failure(std::move(inserted.error()));
  }
  co_return std::expected<void, MigrateFailure>{};
}

// `apply`: the migration and its bookkeeping in one transaction, unless it is `no_tx`, then the
// time it took, in nanoseconds. A failure inside the transaction leaves it open; the caller
// closes the connection, and the server rolls it back.
asio::awaitable<std::expected<void, MigrateFailure>> apply(Connection* connection,
                                                           const Migration* migration) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await asio::this_coro::executor;
  const auto start = std::chrono::steady_clock::now();
  if (migration->no_tx) {
    auto executed = co_await execute_migration(connection, migration);
    if (!executed) {
      co_return Failed(std::move(executed.error()));
    }
  } else {
    auto begun = co_await begin(*connection);
    if (!begun) {
      co_return execute_failure(std::move(begun.error()));
    }
    auto executed = co_await execute_migration(connection, migration);
    if (!executed) {
      co_return Failed(std::move(executed.error()));
    }
    auto committed = co_await commit(*connection);
    if (!committed) {
      co_return execute_failure(std::move(committed.error()));
    }
  }
  const std::int64_t elapsed =
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start)
          .count();
  auto updated = co_await query(std::string(UPDATE_EXECUTION_TIME))
                     .bind(elapsed)
                     .bind(migration->version)
                     .execute(*connection);
  if (!updated) {
    co_return execute_failure(std::move(updated.error()));
  }
  co_return std::expected<void, MigrateFailure>{};
}

// `Migrator::run_direct` with locking on and `ignore_missing` off.
asio::awaitable<std::expected<void, MigrateFailure>> run_direct(Connection* connection) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await asio::this_coro::executor;
  auto locked = co_await advisory(connection, "SELECT pg_advisory_lock($1)");
  if (!locked) {
    co_return execute_failure(std::move(locked.error()));
  }

  auto created = co_await execute_script(*connection, std::string(CREATE_MIGRATIONS_TABLE));
  if (!created) {
    co_return execute_failure(std::move(created.error()));
  }

  auto dirty = co_await query_scalar<std::int64_t>(
                   "SELECT version FROM _sqlx_migrations WHERE success = false ORDER BY version "
                   "LIMIT 1")
                   .fetch_optional(*connection);
  if (!dirty) {
    co_return execute_failure(std::move(dirty.error()));
  }
  if (*dirty) {
    co_return migrate_failure(MigrateErrorKind::Dirty, **dirty);
  }

  auto applied = co_await query_as<std::tuple<std::int64_t, std::vector<std::uint8_t>>>(
                     "SELECT version, checksum FROM _sqlx_migrations ORDER BY version")
                     .fetch_all(*connection);
  if (!applied) {
    co_return execute_failure(std::move(applied.error()));
  }
  const std::span<const Migration> migrations = embedded_migrations();
  // `validate_applied_migrations`.
  for (const auto& [version, checksum] : *applied) {
    if (std::ranges::find(migrations, version, &Migration::version) == migrations.end()) {
      co_return migrate_failure(MigrateErrorKind::VersionMissing, version);
    }
  }

  for (const Migration& migration : migrations) {
    const auto found = std::ranges::find_if(
        *applied, [&](const auto& row) { return std::get<0>(row) == migration.version; });
    if (found != applied->end()) {
      if (!std::ranges::equal(std::get<1>(*found), migration.checksum)) {
        co_return migrate_failure(MigrateErrorKind::VersionMismatch, migration.version);
      }
      continue;
    }
    auto done = co_await apply(connection, &migration);
    if (!done) {
      co_return Failed(std::move(done.error()));
    }
  }

  auto unlocked = co_await advisory(connection, "SELECT pg_advisory_unlock($1)");
  if (!unlocked) {
    co_return execute_failure(std::move(unlocked.error()));
  }
  co_return std::expected<void, MigrateFailure>{};
}

// `Migrator::run(pool)`: one connection for the whole run.
asio::awaitable<std::expected<void, MigrateFailure>> run(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto cancellation = co_await asio::this_coro::cancellation_state;
  auto acquired = co_await pool.acquire();
  if (!acquired) {
    co_return execute_failure(std::move(acquired.error()));
  }
  if (cancelled(cancellation)) {
    co_return execute_failure(detail::cancelled_error());
  }
  PoolConnection connection = std::move(*acquired);
  auto done = co_await run_direct(&*connection);
  // sqlx's run stops at its first error without `unlock`, and its connection goes back to the
  // pool still holding the session lock, where a later run on another connection of the pool
  // waits on it for ever. The port closes the connection: the session ends, and the server
  // releases the lock and rolls back any transaction the run left open.
  if (!done) {
    connection->close();
  }
  co_return done;
}

std::string migrate_error_text(const MigrateFailure& failure) {
  const std::string version = std::to_string(failure.version);
  const std::string source = failure.source ? to_string(*failure.source) : std::string{};
  switch (failure.migrate_error) {
  case MigrateErrorKind::Execute:
    return "while executing migrations: " + source;
  case MigrateErrorKind::ExecuteMigration:
    return "while executing migration " + version + ": " + source;
  case MigrateErrorKind::Source:
    return "while resolving migrations: " + source;
  case MigrateErrorKind::VersionMissing:
    return "migration " + version +
           " was previously applied but is missing in the resolved migrations";
  case MigrateErrorKind::VersionMismatch:
    return "migration " + version + " was previously applied but has been modified";
  case MigrateErrorKind::VersionNotPresent:
    return "migration " + version + " is not present in the migration source";
  case MigrateErrorKind::VersionTooOld:
    return "migration " + version + " is older than the latest applied migration " +
           std::to_string(failure.latest);
  case MigrateErrorKind::VersionTooNew:
    return "migration " + version + " is newer than the latest applied migration " +
           std::to_string(failure.latest);
  case MigrateErrorKind::ForceNotSupported:
    return "database driver does not support force-dropping a database (Only PostgreSQL)";
  case MigrateErrorKind::InvalidMixReversibleAndSimple:
    return "cannot mix reversible migrations with simple migrations. All migrations should be "
           "reversible or simple migrations";
  case MigrateErrorKind::Dirty:
    return "migration " + version +
           " is partially applied; fix and remove row from `_sqlx_migrations` table";
  }
  return {};
}

} // namespace

std::string to_string(const MigrateFailure& failure) {
  switch (failure.kind) {
  case MigrateFailure::Kind::PredatesBaseline:
    return "this database predates v2.3.1 (its migration history stops before 0077); upgrade to "
           "v2.3.1 and run its migrations first";
  case MigrateFailure::Kind::DirtyHistory:
    return "migration version " + std::to_string(failure.version) +
           " is recorded as failed; repair the database's migration history before upgrading "
           "across the baseline";
  case MigrateFailure::Kind::Migrate:
    return migrate_error_text(failure);
  case MigrateFailure::Kind::Sql:
    return failure.source ? to_string(*failure.source) : std::string{};
  }
  return {};
}

std::vector<std::string> error_chain(const MigrateFailure& failure) {
  // `Sql` and `Migrate` are `#[error(transparent)]`: their Display and source are the inner
  // error's.
  if (failure.kind == MigrateFailure::Kind::Sql && failure.source) {
    return error_chain(*failure.source);
  }
  std::vector<std::string> chain{to_string(failure)};
  if (failure.kind != MigrateFailure::Kind::Migrate || !failure.source) {
    return chain;
  }
  switch (failure.migrate_error) {
  case MigrateErrorKind::Execute:
  case MigrateErrorKind::ExecuteMigration:
    // `#[from] Error` and `#[source] Error`.
    std::ranges::move(error_chain(*failure.source), std::back_inserter(chain));
    break;
  case MigrateErrorKind::Source:
    // `#[source] BoxDynError`.
    chain.push_back(failure.source->message);
    break;
  default:
    break;
  }
  return chain;
}

std::int64_t sqlx_lock_id(std::string_view database_name) {
  // 0x3d32ad9e chosen by fair dice roll, as sqlx says.
  return std::int64_t{0x3d32ad9e} * std::int64_t{detail::crc32_iso_hdlc(database_name)};
}

asio::awaitable<std::expected<void, MigrateFailure>> migrate(Pool pool, MigrateLog log) {
  auto collapsed = co_await collapse(pool, std::move(log));
  if (!collapsed) {
    co_return collapsed;
  }
  co_return co_await run(std::move(pool));
}

} // namespace eros::store
