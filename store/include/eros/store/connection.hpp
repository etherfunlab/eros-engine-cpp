// SPDX-License-Identifier: MIT
#pragma once

// One Postgres connection, as sqlx-postgres 0.8.6's `PgConnection`: libpq in non-blocking mode, its
// socket watched on the Asio event loop it connected on.

#include "eros/store/error.hpp"
#include "eros/store/options.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <memory>
#include <string>

namespace eros::store {

namespace detail {
struct ConnectionState;
struct ConnectionAccess;
} // namespace detail

// A connection is used by one coroutine at a time; the coroutine may run on any thread of the
// execution context the connection was made on. That context must outlive the connection. A
// coroutine cancelled in the middle of an operation sends the server a cancel request and leaves
// the connection dirty: `is_clean()` is false from then on, and the connection is only good for
// closing.
class Connection {
public:
  // `PgConnection::connect_with`: the session `libpq_params(options)` starts, its socket watched on
  // the calling coroutine's executor. A host name is resolved first, on that executor. A setting
  // that holds a NUL, which libpq would cut short there, is a `Configuration` error, and nothing is
  // sent.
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

private:
  friend struct detail::ConnectionAccess;
  explicit Connection(std::unique_ptr<detail::ConnectionState> state);

  std::unique_ptr<detail::ConnectionState> state_;
};

// `Executor::execute(conn, sql)` without arguments: the text over the simple query protocol, so it
// may hold several statements; they run until the first that fails. Text that holds a NUL is
// refused, as the server refuses it from sqlx: `invalid message format`, and nothing runs.
//
// The caller owns the connection for the whole await, as sqlx's `&mut PgConnection`.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-reference-coroutine-parameters): caller owns the
// connection for the whole await
boost::asio::awaitable<std::expected<void, Error>> execute_script(Connection& connection,
                                                                  std::string sql);

// sqlx-postgres's `PgTransactionManager` at depth 0, the only depth the port uses. A transaction
// has no guard: a connection left inside one is not clean, so the pool closes it instead of
// taking it back, and the server rolls the transaction back.
//
// `begin`: `BEGIN` over the simple query protocol; `BeginFailed` when the session is not then in
// a transaction.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-reference-coroutine-parameters): caller owns the
// connection for the whole await
boost::asio::awaitable<std::expected<void, Error>> begin(Connection& connection);
// `COMMIT`.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-reference-coroutine-parameters): caller owns the
// connection for the whole await
boost::asio::awaitable<std::expected<void, Error>> commit(Connection& connection);
// `ROLLBACK`.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-reference-coroutine-parameters): caller owns the
// connection for the whole await
boost::asio::awaitable<std::expected<void, Error>> rollback(Connection& connection);

// `Connection::ping`: a `Sync`, answered by `ReadyForQuery`. No statement reaches the server.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-reference-coroutine-parameters): caller owns the
// connection for the whole await
boost::asio::awaitable<std::expected<void, Error>> ping(Connection& connection);

} // namespace eros::store
