// SPDX-License-Identifier: MIT
#include "eros/store/error.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <utility>
#include <vector>

using namespace eros::store;

TEST_CASE("error::display_text") {
  // Each variant of `sqlx::Error` in sqlx-core 0.8.6 `error.rs`, with the text its `#[error(...)]`
  // gives for the interpolated text `m`.
  const std::vector<std::pair<ErrorKind, std::string>> cases = {
      {ErrorKind::Configuration, "error with configuration: m"},
      {ErrorKind::InvalidArgument, "m"},
      {ErrorKind::Database, "error returned from database: m"},
      {ErrorKind::Io, "error communicating with database: m"},
      {ErrorKind::Tls, "error occurred while attempting to establish a TLS connection: m"},
      {ErrorKind::Protocol, "encountered unexpected or invalid data: m"},
      {
          ErrorKind::RowNotFound,
          "no rows returned by a query that expected to return at least one row",
      },
      {ErrorKind::TypeNotFound, "type named m not found"},
      {ErrorKind::ColumnIndexOutOfBounds, "column index out of bounds: m"},
      {ErrorKind::ColumnNotFound, "no column found for name: m"},
      {ErrorKind::ColumnDecode, "error occurred while decoding column m"},
      {ErrorKind::Encode, "error occurred while encoding a value: m"},
      {ErrorKind::Decode, "error occurred while decoding: m"},
      {ErrorKind::AnyDriverError, "error in Any driver mapping: m"},
      {ErrorKind::PoolTimedOut, "pool timed out while waiting for an open connection"},
      {ErrorKind::PoolClosed, "attempted to acquire a connection on a closed pool"},
      {ErrorKind::WorkerCrashed, "attempted to communicate with a crashed background worker"},
      {ErrorKind::Migrate, "m"},
      {
          ErrorKind::InvalidSavePointStatement,
          "attempted to call begin_with at non-zero transaction depth",
      },
      {
          ErrorKind::BeginFailed,
          "got unexpected connection status after attempting to begin transaction",
      },
  };
  REQUIRE(cases.size() == 20);
  for (const auto& [kind, text] : cases) {
    INFO(static_cast<int>(kind));
    CHECK(to_string(Error{.kind = kind, .message = "m"}) == text);
  }
}

TEST_CASE("error::database_error_carries_server_fields") {
  const Error error{
      .kind = ErrorKind::Database,
      .message = "duplicate key value violates unique constraint \"t_pkey\"",
      .database =
          DatabaseError{
              .code = "23505",
              .message = "duplicate key value violates unique constraint \"t_pkey\"",
              .detail = "Key (id)=(1) already exists.",
              .hint = std::nullopt,
              .constraint = "t_pkey",
              .table = "t",
              .column = std::nullopt,
              .severity = "ERROR",
          },
  };
  CHECK(to_string(error) == "error returned from database: duplicate key value violates unique "
                            "constraint \"t_pkey\"");
  REQUIRE(error.database.has_value());
  CHECK(error.database->code == "23505");
  CHECK(error.database->constraint == "t_pkey");
}

TEST_CASE("error::chain") {
  // A variant without `#[source]` ends the chain at once.
  CHECK(error_chain(Error{.kind = ErrorKind::RowNotFound, .message = {}}) ==
        std::vector<std::string>{
            "no rows returned by a query that expected to return at least one row"});
  CHECK(error_chain(Error{.kind = ErrorKind::Protocol, .message = "m"}) ==
        std::vector<std::string>{"encountered unexpected or invalid data: m"});
  // `Database(#[source] Box<dyn DatabaseError>)`: `PgDatabaseError` shows its message.
  CHECK(
      error_chain(Error{.kind = ErrorKind::Database, .message = "relation \"t\" does not exist"}) ==
      std::vector<std::string>{"error returned from database: relation \"t\" does not exist",
                               "relation \"t\" does not exist"});
  // `Io(#[from] io::Error)`.
  CHECK(error_chain(Error{.kind = ErrorKind::Io, .message = "Connection refused (os error 61)"}) ==
        std::vector<std::string>{
            "error communicating with database: Connection refused (os error 61)",
            "Connection refused (os error 61)"});
  // `ColumnDecode { index, #[source] source }`: the source is the decode error alone, after an
  // index written as `{index:?}`.
  CHECK(error_chain(Error{.kind = ErrorKind::ColumnDecode,
                          .message = "\"a: \\\"b\\\"\": unexpected null; try decoding as an "
                                     "`Option`"}) ==
        std::vector<std::string>{"error occurred while decoding column \"a: \\\"b\\\"\": "
                                 "unexpected null; try decoding as an `Option`",
                                 "unexpected null; try decoding as an `Option`"});
  CHECK(
      error_chain(Error{.kind = ErrorKind::ColumnDecode, .message = "3: bad: value"}) ==
      std::vector<std::string>{"error occurred while decoding column 3: bad: value", "bad: value"});
  // `Configuration(#[source] BoxDynError)` with a plain message: the message is the last link.
  CHECK(error_chain(Error{.kind = ErrorKind::Configuration, .message = "invalid port number"}) ==
        std::vector<std::string>{"error with configuration: invalid port number",
                                 "invalid port number"});
  // `Error::config(Error::Configuration(..))`: the inner sqlx error is a link of its own, and its
  // message one more.
  CHECK(error_chain(Error{.kind = ErrorKind::Configuration,
                          .message = "error with configuration: unknown value \"bogus\" for "
                                     "`ssl_mode`"}) ==
        std::vector<std::string>{
            "error with configuration: error with configuration: unknown value \"bogus\" for "
            "`ssl_mode`",
            "error with configuration: unknown value \"bogus\" for `ssl_mode`",
            "unknown value \"bogus\" for `ssl_mode`"});
}
