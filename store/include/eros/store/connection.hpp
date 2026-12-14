// SPDX-License-Identifier: MIT
#pragma once

// One Postgres connection, as sqlx-postgres 0.8.6's `PgConnection`: libpq in non-blocking mode, its
// socket watched on the Asio event loop of the coroutine that uses it.

#include "eros/store/error.hpp"
#include "eros/store/options.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <memory>
#include <string>

// libpq's `PGconn`.
struct pg_conn;

namespace eros::store {

namespace detail {
struct ConnectionState;
struct ConnectionAccess;
} // namespace detail

// A connection is used by one coroutine at a time; the coroutine may run on any thread. A
// coroutine cancelled in the middle of an operation sends the server a cancel request and leaves
// the connection dirty: `is_clean()` is false from then on, and the connection is only good for
// closing.
class Connection {
public:
  // `PgConnection::connect_with`: the session `libpq_params(options)` starts, its socket watched on
  // the calling coroutine's executor.
  static boost::asio::awaitable<std::expected<Connection, Error>> connect(ConnectOptions options);

  // No connection, as a closed one. Asio's `co_spawn` needs a result it can default-construct.
  Connection();
  Connection(Connection&& other) noexcept;
  Connection& operator=(Connection&& other) noexcept;
  Connection(const Connection&) = delete;
  Connection& operator=(const Connection&) = delete;
  ~Connection();

  // Idle, outside a transaction, with no result left unread: fit to hand to another user.
  [[nodiscard]] bool is_clean() const;

  // Sends the server `Terminate` and closes the socket. Nothing else may be called on a closed
  // connection but `is_clean`, which is false, and the destructor.
  void close();

  // The libpq connection, null once closed. For this library's modules and its tests.
  [[nodiscard]] pg_conn* native_handle() const;

private:
  friend struct detail::ConnectionAccess;
  explicit Connection(std::unique_ptr<detail::ConnectionState> state);

  std::unique_ptr<detail::ConnectionState> state_;
};

// `Executor::execute(conn, sql)` without arguments: the text over the simple query protocol, so it
// may hold several statements; they run until the first that fails. The text ends at its first NUL.
//
// The caller owns the connection for the whole await, as sqlx's `&mut PgConnection`.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-reference-coroutine-parameters): caller owns the
// connection for the whole await
boost::asio::awaitable<std::expected<void, Error>> execute_script(Connection& connection,
                                                                  std::string sql);

// `Connection::ping`: a `Sync`, answered by `ReadyForQuery`. No statement reaches the server.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-reference-coroutine-parameters): caller owns the
// connection for the whole await
boost::asio::awaitable<std::expected<void, Error>> ping(Connection& connection);

} // namespace eros::store
