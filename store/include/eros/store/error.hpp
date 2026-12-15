// SPDX-License-Identifier: MIT
#pragma once

// The store's error type: `sqlx::Error` of sqlx-core 0.8.6, one kind per variant, with the Display
// text of each variant.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace eros::store {

// The variants of `sqlx::Error`, in its order. `Error::message` holds what the variant's
// `#[error(...)]` interpolates, as the text sqlx shows:
//   Configuration, InvalidArgument, Database, Io, Tls, Protocol, ColumnNotFound, Encode, Decode,
//   AnyDriverError, Migrate: the `{0}` text. For `Database` it equals `Error::database->message`.
//   TypeNotFound: the `type_name`.
//   ColumnIndexOutOfBounds: `the len is {len}, but the index is {index}`.
//   ColumnDecode: `{index}: {source}`.
//   RowNotFound, PoolTimedOut, PoolClosed, WorkerCrashed, InvalidSavePointStatement, BeginFailed:
//   no text; `message` is empty.
enum class ErrorKind : std::uint8_t {
  Configuration,
  InvalidArgument,
  Database,
  Io,
  Tls,
  Protocol,
  RowNotFound,
  TypeNotFound,
  ColumnIndexOutOfBounds,
  ColumnNotFound,
  ColumnDecode,
  Encode,
  Decode,
  AnyDriverError,
  PoolTimedOut,
  PoolClosed,
  WorkerCrashed,
  Migrate,
  InvalidSavePointStatement,
  BeginFailed,
};

// What the server reported, as `PgDatabaseError` exposes it.
struct DatabaseError {
  // The SQLSTATE.
  std::string code;
  std::string message;
  std::optional<std::string> detail;
  std::optional<std::string> hint;
  std::optional<std::string> constraint;
  std::optional<std::string> table;
  std::optional<std::string> column;
  // The severity in the server's own, untranslated spelling: `ERROR`, `FATAL`, `PANIC`...
  std::string severity;
};

struct Error {
  ErrorKind kind;
  std::string message;
  // Set for `ErrorKind::Database`.
  std::optional<DatabaseError> database = std::nullopt;
};

// The Display text of the sqlx error: `error with configuration: {message}` for `Configuration`,
// and so on for each kind.
std::string to_string(const Error& error);

// What anyhow prints for the error: its Display, then the Display of its `#[source]`, for the
// variants that have one. The source of `Database` is the server's message; of `ColumnDecode`, the
// decode error's text; of every other such variant, its `{0}` text. A `Configuration` message that
// is itself a `Configuration` error's text, as `Error::config` wrapping a `sqlx::Error` gives, adds
// that inner error's message as one more link.
std::vector<std::string> error_chain(const Error& error);

} // namespace eros::store
