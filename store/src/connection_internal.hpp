// SPDX-License-Identifier: MIT
#pragma once

// What the store's modules share about a connection: its state, the steps of an exchange with the
// server, and how libpq's failures become sqlx's errors.

#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/system/error_code.hpp>

#include <libpq-fe.h>

#include <expected>
#include <memory>
#include <optional>
#include <string_view>

namespace eros::store::detail {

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
};

struct ConnectionAccess {
  static ConnectionState* state(Connection& connection) { return connection.state_.get(); }
};

struct ResultDeleter {
  void operator()(PGresult* result) const { PQclear(result); }
};
using Result = std::unique_ptr<PGresult, ResultDeleter>;

// `PQflush` until libpq has sent everything it holds, waiting for the socket to take more.
boost::asio::awaitable<std::optional<Error>> flush(ConnectionState* state);

// The next result of what was sent, null when there is none left: input read until libpq is no
// longer busy, then `PQgetResult`.
boost::asio::awaitable<std::expected<Result, Error>> next_result(ConnectionState* state);

// The error a failed result reports: the server's, with its fields, or one libpq raised itself.
Error result_error(const PGresult* result);

// An error libpq raised itself after the connection was made, from its message: sqlx's error for
// the same failure.
Error libpq_error(std::string_view message);

// The error of a failed host name lookup, as std's `cvt_gai` writes it.
Error lookup_error(const boost::system::error_code& error);

// The error of a failed `PQconnectPoll`, from libpq's message: sqlx's error for the same failure.
Error connect_error(std::string_view message);

} // namespace eros::store::detail
