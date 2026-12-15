// SPDX-License-Identifier: MIT
#pragma once

// What the store's modules share about a connection: its state, the steps of an exchange with the
// server, and how libpq's failures become sqlx's errors.

#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/posix/stream_descriptor.hpp>

#include <libpq-fe.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace eros::store::detail {

struct TypeInfo;

struct ConnectionState {
  explicit ConnectionState(const boost::asio::any_io_executor& executor) : socket(executor) {}
  ConnectionState(const ConnectionState&) = delete;
  ConnectionState& operator=(const ConnectionState&) = delete;
  ConnectionState(ConnectionState&&) = delete;
  ConnectionState& operator=(ConnectionState&&) = delete;
  // `PQfinish`, then the socket's duplicate closed.
  ~ConnectionState();

  PGconn* conn = nullptr;
  // A duplicate of libpq's socket, watched for readiness. libpq may close its own descriptor at
  // any failure; the duplicate keeps the descriptor number Asio has registered from being reused
  // meanwhile, and closing it never touches libpq's.
  boost::asio::posix::stream_descriptor socket;
  // Set when an operation was abandoned or broke midway: a statement may still run, or a result
  // is left unread.
  bool dirty = false;
  // sqlx's `cache_type_info`: the column types this connection has looked up in the catalogue,
  // by OID.
  std::unordered_map<std::uint32_t, std::shared_ptr<const TypeInfo>> types;
};

struct ConnectionAccess {
  static ConnectionState* state(Connection& connection) { return connection.state_.get(); }
};

struct ResultDeleter {
  void operator()(PGresult* result) const { PQclear(result); }
};
using Result = std::unique_ptr<PGresult, ResultDeleter>;

// `PQflush` until libpq has sent everything it holds. Meanwhile the socket is watched for both
// directions, and what the server sends is read, so that neither side waits on the other.
boost::asio::awaitable<std::optional<Error>> flush(ConnectionState* state);

// The next result of what was sent, null when there is none left: input read until libpq is no
// longer busy, then `PQgetResult`.
boost::asio::awaitable<std::expected<Result, Error>> next_result(ConnectionState* state);

// An operating-system error as Rust's `io::Error` writes it: `<message> (os error <code>)`.
std::string os_error_text(int code);

// What a coroutine cancelled midway gets: the error of an operation the system cancelled.
Error cancelled_error();

// The error a failed result reports: the server's, with its fields, or one libpq raised itself.
Error result_error(const PGresult* result);

// An error libpq raised itself after the connection was made, from its message: sqlx's error for
// the same failure.
Error libpq_error(std::string_view message);

// The error of a failed `PQconnectPoll`, from libpq's message: sqlx's error for the same failure.
Error connect_error(std::string_view message);

// sqlx's `err_protocol!` errors from `PgConnection::run`, each ending with the module and line
// that raised it.
// More than 65535 parameters.
Error too_many_arguments(std::size_t count);
// A statement that started a `COPY`, given the status of its result.
Error unexpected_copy(ExecStatusType status);

// What the server answers a message whose SQL text holds a NUL, which libpq cannot send: a
// protocol violation (`08P01`) with `message`. In a transaction block the server's error aborts the
// block, and so does this, with a statement that fails.
boost::asio::awaitable<Error> refuse_nul(Connection* connection, std::string message);

} // namespace eros::store::detail
