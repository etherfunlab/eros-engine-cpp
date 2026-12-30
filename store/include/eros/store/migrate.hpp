// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `eros_engine_store::migrate`: the collapse of a v2.3.1 history onto the baseline, then
// sqlx-core 0.8.6's `Migrator::run` over the embedded migrations, with sqlx-postgres 0.8.6's
// `Migrate` for Postgres.

#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eros::store {

// The variants of sqlx's `MigrateError`, in its order.
enum class MigrateErrorKind : std::uint8_t {
  Execute,
  ExecuteMigration,
  Source,
  VersionMissing,
  VersionMismatch,
  VersionNotPresent,
  VersionTooOld,
  VersionTooNew,
  ForceNotSupported,
  InvalidMixReversibleAndSimple,
  Dirty,
};

// Upstream's `MigrateFailure`.
struct MigrateFailure {
  enum class Kind : std::uint8_t { PredatesBaseline, DirtyHistory, Migrate, Sql } kind;
  // For `Kind::Migrate`: which `MigrateError`.
  MigrateErrorKind migrate_error = MigrateErrorKind::Execute;
  // `DirtyHistory`'s version, and the first version of the `MigrateError` variants that carry one.
  std::int64_t version = 0;
  // `VersionTooOld` and `VersionTooNew`: the latest applied migration.
  std::int64_t latest = 0;
  // The inner `sqlx::Error` of `Sql`, and of `Migrate` with `Execute` or `ExecuteMigration`. For
  // `Source`, the resolver's error, as an `InvalidArgument` whose message is its text.
  std::optional<Error> source = std::nullopt;
};

// The Display text, upstream's and sqlx's `#[error(...)]`.
std::string to_string(const MigrateFailure& failure);

// What anyhow prints for the failure: its Display, then the Display of each `source()` after it.
std::vector<std::string> error_chain(const MigrateFailure& failure);

// sqlx-postgres's `generate_lock_id`: `0x3d32ad9e * CRC-32/ISO-HDLC(database_name)`, in i64.
std::int64_t sqlx_lock_id(std::string_view database_name);

// Receives the events upstream's migration logs with `tracing::info!`: the target, upstream's
// module path, and the message followed by its fields.
using MigrateLog = std::function<void(std::string_view target, std::string_view message)>;

// `eros_engine_store::migrate(&pool)`, its events given to `log` when there is one. Precondition:
// runs on the pool's execution context.
boost::asio::awaitable<std::expected<void, MigrateFailure>> migrate(Pool pool, MigrateLog log = {});

} // namespace eros::store
