// SPDX-License-Identifier: MIT
#include "eros/store/connection.hpp"

#include "connection_internal.hpp"
#include "eros/store/error.hpp"
#include "eros/store/options.hpp"
#include "support/test_database.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/error_code.hpp>
#include <catch2/catch_test_macros.hpp>
#include <libpq-fe.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <expected>
#include <filesystem>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace asio = boost::asio;
using namespace eros::store;
using eros::store::testing::run;
using eros::store::testing::TestDatabase;
using namespace std::chrono_literals;

namespace {

// The one value of a statement, read with libpq's blocking `PQexec`.
PGconn* pg(Connection& connection) {
  return eros::store::detail::ConnectionAccess::state(connection)->conn;
}

std::optional<std::string> value_of(Connection& connection, const std::string& sql) {
  PGresult* result = PQexec(pg(connection), sql.c_str());
  std::optional<std::string> value;
  if (PQresultStatus(result) == PGRES_TUPLES_OK && PQntuples(result) == 1) {
    value = PQgetvalue(result, 0, 0);
  }
  PQclear(result);
  return value;
}

// The server's report in `error`; empty when there is none.
DatabaseError database_of(const Error& error) { return error.database.value_or(DatabaseError{}); }

// An event loop that outlives the connections made on it.
struct Loop {
  asio::io_context io;

  std::expected<Connection, Error> connect(ConnectOptions options) {
    return run(io, Connection::connect(std::move(options)));
  }

  std::expected<void, Error> script(Connection& connection, std::string sql) {
    return run(io, execute_script(connection, std::move(sql)));
  }

  std::expected<void, Error> ping(Connection& connection) {
    return run(io, eros::store::ping(connection));
  }
};

// `sql` on `connection`, cancelled after `after`.
asio::awaitable<std::expected<void, Error>>
cancelled_script(Connection* connection, std::string sql, std::chrono::milliseconds after) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  auto [thrown, done] =
      co_await asio::co_spawn(executor, execute_script(*connection, std::move(sql)),
                              asio::cancel_after(after, asio::as_tuple(asio::use_awaitable)));
  if (thrown) {
    std::rethrow_exception(thrown);
  }
  co_return done;
}

} // namespace

TEST_CASE("connection::session_parameters", "[db]") {
  const TestDatabase database;
  Loop loop;
  auto connection = loop.connect(database.options());
  REQUIRE(connection.has_value());
  CHECK(value_of(*connection, "SHOW DateStyle") == "ISO, MDY");
  CHECK(value_of(*connection, "SHOW TimeZone") == "UTC");
  CHECK(value_of(*connection, "SHOW extra_float_digits") == "2");
  CHECK(value_of(*connection, "SHOW client_encoding") == "UTF8");
  CHECK(connection->is_clean());

  // The fixture's URL names the same database.
  const auto from_url = parse_url(database.url(), process_environment());
  REQUIRE(from_url.has_value());
  CHECK(from_url->database == database.name());
}

TEST_CASE("connection::script_runs_statements", "[db]") {
  const TestDatabase database;
  Loop loop;
  auto connection = loop.connect(database.options());
  REQUIRE(connection.has_value());
  const auto done = loop.script(*connection, "CREATE TABLE t(x int); INSERT INTO t VALUES (1);");
  REQUIRE(done.has_value());
  CHECK(value_of(*connection, "SELECT count(*) FROM t") == "1");
  CHECK(connection->is_clean());
}

TEST_CASE("connection::transaction", "[db]") {
  const TestDatabase database;
  Loop loop;
  auto connection = loop.connect(database.options());
  REQUIRE(connection.has_value());
  REQUIRE(loop.script(*connection, "CREATE TABLE t(x int)").has_value());

  REQUIRE(run(loop.io, begin(*connection)).has_value());
  CHECK(!connection->is_clean());
  REQUIRE(loop.script(*connection, "INSERT INTO t VALUES (1)").has_value());
  REQUIRE(run(loop.io, rollback(*connection)).has_value());
  CHECK(connection->is_clean());
  CHECK(value_of(*connection, "SELECT count(*) FROM t") == "0");

  REQUIRE(run(loop.io, begin(*connection)).has_value());
  REQUIRE(loop.script(*connection, "INSERT INTO t VALUES (1)").has_value());
  REQUIRE(run(loop.io, commit(*connection)).has_value());
  CHECK(connection->is_clean());
  CHECK(value_of(*connection, "SELECT count(*) FROM t") == "1");
}

TEST_CASE("connection::database_error_fields", "[db]") {
  const TestDatabase database;
  Loop loop;
  auto connection = loop.connect(database.options());
  REQUIRE(connection.has_value());
  REQUIRE(loop.script(*connection, "CREATE TABLE t (x int, CONSTRAINT t_pk PRIMARY KEY (x)); "
                                   "INSERT INTO t VALUES (1);")
              .has_value());

  const auto failed = loop.script(*connection, "INSERT INTO t VALUES (1)");
  REQUIRE(!failed.has_value());
  const Error& error = failed.error();
  CHECK(error.kind == ErrorKind::Database);
  REQUIRE(error.database.has_value());
  const DatabaseError database_error = database_of(error);
  CHECK(database_error.code == "23505");
  CHECK(database_error.constraint == "t_pk");
  CHECK(database_error.table == "t");
  CHECK(database_error.severity == "ERROR");
  CHECK(database_error.detail == "Key (x)=(1) already exists.");
  CHECK(to_string(error) ==
        "error returned from database: duplicate key value violates unique constraint \"t_pk\"");
  // The failed statement leaves the session idle, fit for the next.
  CHECK(connection->is_clean());
  CHECK(loop.ping(*connection).has_value());
}

TEST_CASE("connection::script_stops_at_first_error", "[db]") {
  const TestDatabase database;
  Loop loop;
  auto connection = loop.connect(database.options());
  REQUIRE(connection.has_value());
  const auto failed =
      loop.script(*connection, "CREATE TABLE t(x int); SELECT 1/0; CREATE TABLE u(x int);");
  REQUIRE(!failed.has_value());
  CHECK(database_of(failed.error()).code == "22012");
  // One implicit transaction: the statements before the error are rolled back too.
  CHECK(value_of(*connection, "SELECT count(*) FROM pg_class WHERE relname IN ('t', 'u')") == "0");
  CHECK(connection->is_clean());
}

TEST_CASE("connection::script_with_nul", "[db]") {
  const TestDatabase database;
  Loop loop;
  auto connection = loop.connect(database.options());
  REQUIRE(connection.has_value());
  REQUIRE(loop.script(*connection, "CREATE TABLE t(x int)").has_value());

  // sqlx sends the whole text; the server reads the query up to the NUL, finds bytes left in the
  // message, and refuses it. Nothing before the NUL runs.
  const auto refused =
      loop.script(*connection, std::string("INSERT INTO t VALUES (1)\0; DROP TABLE t", 39));
  REQUIRE(!refused.has_value());
  CHECK(refused.error().kind == ErrorKind::Database);
  const DatabaseError database_error = database_of(refused.error());
  CHECK(database_error.code == "08P01");
  CHECK(database_error.message == "invalid message format");
  CHECK(database_error.severity == "ERROR");
  CHECK(to_string(refused.error()) == "error returned from database: invalid message format");
  CHECK(value_of(*connection, "SELECT count(*) FROM t") == "0");
  CHECK(connection->is_clean());

  // The server's error aborts a transaction block it lands in.
  REQUIRE(run(loop.io, begin(*connection)).has_value());
  REQUIRE(loop.script(*connection, "INSERT INTO t VALUES (2)").has_value());
  const auto in_block = loop.script(*connection, std::string("SELECT 1\0", 9));
  REQUIRE(!in_block.has_value());
  CHECK(database_of(in_block.error()).code == "08P01");
  const auto after = loop.script(*connection, "SELECT 1");
  REQUIRE(!after.has_value());
  CHECK(database_of(after.error()).code == "25P02");
  // In a failed block, the server still answers the message first.
  const auto failed_block = loop.script(*connection, std::string("SELECT 1\0", 9));
  REQUIRE(!failed_block.has_value());
  CHECK(database_of(failed_block.error()).code == "08P01");
  REQUIRE(run(loop.io, commit(*connection)).has_value());
  CHECK(value_of(*connection, "SELECT count(*) FROM t") == "0");
}

TEST_CASE("connection::cancel_discards", "[db]") {
  const TestDatabase database;
  Loop loop;
  auto connection = loop.connect(database.options());
  REQUIRE(connection.has_value());
  const int pid = PQbackendPID(pg(*connection));

  const auto started = std::chrono::steady_clock::now();
  const auto cancelled = run(loop.io, cancelled_script(&*connection, "SELECT pg_sleep(30)", 200ms));
  CHECK(std::chrono::steady_clock::now() - started < 5s);
  REQUIRE(!cancelled.has_value());
  CHECK(cancelled.error().kind == ErrorKind::Io);
  CHECK(!connection->is_clean());

  // The server got the cancel request: the backend left the statement and waits, idle.
  auto observer = loop.connect(database.options());
  REQUIRE(observer.has_value());
  const std::string state_sql =
      "SELECT state FROM pg_stat_activity WHERE pid = " + std::to_string(pid);
  std::optional<std::string> state = value_of(*observer, state_sql);
  while (state != "idle" && std::chrono::steady_clock::now() - started < 5s) {
    std::this_thread::sleep_for(20ms);
    state = value_of(*observer, state_sql);
  }
  CHECK(state == "idle");
  CHECK(value_of(*observer, "SELECT query FROM pg_stat_activity WHERE pid = " +
                                std::to_string(pid)) == "SELECT pg_sleep(30)");
}

TEST_CASE("connection::ping", "[db]") {
  const TestDatabase database;
  Loop loop;
  auto connection = loop.connect(database.options());
  REQUIRE(connection.has_value());
  CHECK(loop.ping(*connection).has_value());
  CHECK(connection->is_clean());

  // A backend that is gone: its last words are the error.
  const int pid = PQbackendPID(pg(*connection));
  auto other = loop.connect(database.options());
  REQUIRE(other.has_value());
  REQUIRE(value_of(*other, "SELECT pg_terminate_backend(" + std::to_string(pid) + ")") == "t");
  const auto failed = loop.ping(*connection);
  REQUIRE(!failed.has_value());
  CHECK(failed.error().kind == ErrorKind::Database);
  CHECK(database_of(failed.error()).code == "57P01");
  CHECK(!connection->is_clean());
}

TEST_CASE("connection::server_error_on_connect", "[db]") {
  const TestDatabase database;
  Loop loop;
  ConnectOptions options = database.options();
  options.database = database.name() + "_missing";
  const auto failed = loop.connect(options);
  REQUIRE(!failed.has_value());
  CHECK(failed.error().kind == ErrorKind::Database);
  REQUIRE(failed.error().database.has_value());
  CHECK(database_of(failed.error()).code == "3D000");
  CHECK(database_of(failed.error()).severity == "FATAL");
  CHECK(to_string(failed.error()) == "error returned from database: database \"" + database.name() +
                                         "_missing\" does not exist");
}

TEST_CASE("connection::connect_refused") {
  const auto options =
      parse_url("postgres://localhost:1/postgres",
                [](std::string_view) -> std::optional<std::string> { return std::nullopt; });
  REQUIRE(options.has_value());
  Loop loop;
  const auto failed = loop.connect(*options);
  REQUIRE(!failed.has_value());
  CHECK(failed.error().kind == ErrorKind::Io);
  // `io::Error`'s Display of the last address's `ECONNREFUSED`.
  CHECK(to_string(failed.error()) ==
        "error communicating with database: " + std::generic_category().message(ECONNREFUSED) +
            " (os error " + std::to_string(ECONNREFUSED) + ")");
}

// libpq reads each setting as a C string, so a NUL would cut it short and connect with what comes
// before it: a different database, user or password. The connection is refused before anything is
// sent.
TEST_CASE("connection::connect_refuses_nul") {
  const auto none = [](std::string_view) -> std::optional<std::string> { return std::nullopt; };
  for (const std::string_view url : {
           "postgres://u@localhost:1/production%00suffix",
           "postgres://u%00x@localhost:1/db",
           "postgres://u:pass%00word@localhost:1/db",
           "postgres://u@localhost:1/db?options=-c%20a%3Db%00c",
           "postgres://u@localhost:1/db?application_name=a%00b",
           "postgres://u@localhost:1/db?host=%2Ftmp%00x",
       }) {
    INFO(url);
    const auto options = parse_url(url, none);
    REQUIRE(options.has_value());
    Loop loop;
    const auto failed = loop.connect(*options);
    REQUIRE(!failed.has_value());
    CHECK(failed.error().kind == ErrorKind::Configuration);
    CHECK(to_string(failed.error())
              .starts_with(
                  "error with configuration: nul byte found in provided data at position: "));
  }
  ConnectOptions options;
  options.host = "localhost";
  options.port = 1;
  options.username = "u";
  options.database = std::string("production\0suffix", 17);
  Loop loop;
  const auto failed = loop.connect(options);
  REQUIRE(!failed.has_value());
  CHECK(to_string(failed.error()) ==
        "error with configuration: nul byte found in provided data at position: 10");
}

// sqlx connects to the one path `<dir>/.s.PGSQL.<port>`; libpq reads a comma in `host` as
// separating hosts, and would go on to the next. The port tries the one path, as sqlx does.
TEST_CASE("connection::socket_directory_with_a_comma") {
  const auto none = [](std::string_view) -> std::optional<std::string> { return std::nullopt; };
  SECTION("a path that does not exist is sqlx's I/O error, and nothing else is tried") {
    const auto options = parse_url("postgres://u@localhost:1/db?host=%2Fmissing%2C127.0.0.1", none);
    REQUIRE(options.has_value());
    Loop loop;
    const auto failed = loop.connect(*options);
    REQUIRE(!failed.has_value());
    CHECK(failed.error().kind == ErrorKind::Io);
    CHECK(failed.error().message ==
          std::generic_category().message(ENOENT) + " (os error " + std::to_string(ENOENT) + ")");
  }
  SECTION("a socket that exists is refused: libpq cannot reach it") {
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path() /
        ("eros,comma-" + std::to_string(getpid()) + "-" + std::to_string(std::rand()));
    std::filesystem::create_directory(directory);
    const std::string path = (directory / ".s.PGSQL.5999").string();
    const int listener = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    REQUIRE(path.size() < sizeof address.sun_path);
    std::ranges::copy(path, std::begin(address.sun_path));
    REQUIRE(bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0);
    REQUIRE(listen(listener, 1) == 0);
    ConnectOptions options;
    options.host = directory.string();
    options.port = 5999;
    options.username = "u";
    Loop loop;
    const auto failed = loop.connect(options);
    close(listener);
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    REQUIRE(!failed.has_value());
    CHECK(failed.error().kind == ErrorKind::Configuration);
    CHECK(to_string(failed.error()) ==
          "error with configuration: libpq cannot connect to a socket directory whose path holds "
          "a comma: " +
              directory.string());
  }
}

TEST_CASE("connection::connect_error_text") {
  using eros::store::detail::connect_error;
  SECTION("every address refused: the last one's error") {
    const std::string refused = std::generic_category().message(ECONNREFUSED);
    const Error error =
        connect_error("connection to server at \"localhost\" (::1), port 1 failed: " + refused +
                      "\n\tIs the server running on that host and accepting TCP/IP connections?\n"
                      "connection to server at \"localhost\" (127.0.0.1), port 1 failed: " +
                      std::generic_category().message(ETIMEDOUT) +
                      "\n\tIs the server running on that host and accepting TCP/IP connections?\n");
    CHECK(error.kind == ErrorKind::Io);
    CHECK(error.message == std::generic_category().message(ETIMEDOUT) + " (os error " +
                               std::to_string(ETIMEDOUT) + ")");
  }
  SECTION("the server's error, read from libpq's verbose text") {
    const Error error = connect_error(
        "connection to server at \"localhost\" (::1), port 5432 failed: FATAL:  28P01: password "
        "authentication failed for user \"u\"\nLOCATION:  auth_failed, auth.c:323\n");
    CHECK(error.kind == ErrorKind::Database);
    CHECK(error.message == "password authentication failed for user \"u\"");
    REQUIRE(error.database.has_value());
    CHECK(database_of(error).code == "28P01");
    CHECK(database_of(error).severity == "FATAL");
    CHECK(!database_of(error).detail.has_value());
  }
  SECTION("TLS required, refused by the server") {
    const Error error =
        connect_error("connection to server at \"localhost\" (::1), port 5432 "
                      "failed: server does not support SSL, but SSL was required\n");
    CHECK(error.kind == ErrorKind::Tls);
    CHECK(error.message == "server does not support TLS");
  }
  SECTION("the stream ends: sqlx's end of file on a message header") {
    const Error error =
        connect_error("connection to server at \"h\" (192.0.2.1), port 5432 failed: server closed "
                      "the connection unexpectedly\n\tThis probably means the server terminated "
                      "abnormally\n\tbefore or while processing the request.\n");
    CHECK(error.kind == ErrorKind::Io);
    CHECK(error.message == "expected to read 5 bytes, got 0 bytes at EOF");
  }
}

TEST_CASE("connection::libpq_error_text") {
  using eros::store::detail::libpq_error;
  const Error reset = libpq_error(
      "could not receive data from server: " + std::generic_category().message(ECONNRESET) + "\n");
  CHECK(reset.kind == ErrorKind::Io);
  CHECK(reset.message == std::generic_category().message(ECONNRESET) + " (os error " +
                             std::to_string(ECONNRESET) + ")");
}

TEST_CASE("connection::close", "[db]") {
  const TestDatabase database;
  Loop loop;
  auto connection = loop.connect(database.options());
  REQUIRE(connection.has_value());
  Connection moved = std::move(*connection);
  CHECK(moved.is_clean());
  moved.close();
  CHECK(!moved.is_clean());
}

TEST_CASE("connection::resolves_host_names", "[db]") {
  const TestDatabase database;
  ConnectOptions options = database.options();
  if (options.socket || options.host.starts_with('/')) {
    SKIP("DATABASE_URL names a socket");
  }
  options.host = "localhost";
  Loop loop;
  auto connection = loop.connect(options);
  REQUIRE(connection.has_value());

  // libpq gets the addresses tokio would try, in resolver order, and the name for everything else.
  asio::ip::tcp::resolver resolver{loop.io};
  std::vector<std::string> names;
  std::string addresses;
  for (const auto& entry : resolver.resolve("localhost", "")) {
    const std::string address = entry.endpoint().address().to_string();
    addresses += (addresses.empty() ? "" : ",") + address;
    names.push_back(address);
  }
  std::optional<std::string> hostaddr;
  PQconninfoOption* info = PQconninfo(pg(*connection));
  for (const PQconninfoOption* option = info; option->keyword != nullptr; ++option) {
    if (std::string_view{option->keyword} == "hostaddr" && option->val != nullptr) {
      hostaddr = option->val;
    }
  }
  PQconninfoFree(info);
  CHECK(hostaddr == addresses);
  CHECK(std::string_view{PQhost(pg(*connection))} == "localhost");
  CHECK(std::ranges::contains(names, std::string{PQhostaddr(pg(*connection))}));
}

namespace {

using asio::ip::tcp;

auto tuple_token() { return asio::as_tuple(asio::use_awaitable); }

// Copies `from` to `to` until either ends, then closes both.
asio::awaitable<void> relay(std::shared_ptr<tcp::socket> from, std::shared_ptr<tcp::socket> to) {
  std::array<char, 8192> buffer{};
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.NullDereference)
  while (true) {
    auto [read_error, read] = co_await from->async_read_some(asio::buffer(buffer), tuple_token());
    if (read_error) {
      break;
    }
    auto [write_error, written] =
        co_await asio::async_write(*to, asio::buffer(buffer.data(), read), tuple_token());
    if (write_error) {
      break;
    }
  }
  boost::system::error_code ignored;
  std::ignore = from->close(ignored);
  std::ignore = to->close(ignored);
}

// The first connection `acceptor` takes is relayed to `upstream`. The second is read until it
// ends and never answered; `received` counts its bytes.
asio::awaitable<void> relay_then_ignore(tcp::acceptor acceptor, tcp::endpoint upstream,
                                        std::shared_ptr<std::size_t> received) {
  const auto executor = co_await asio::this_coro::executor;
  auto [accept_error, client] = co_await acceptor.async_accept(tuple_token());
  if (accept_error) {
    co_return;
  }
  auto server = std::make_shared<tcp::socket>(executor);
  auto [connect_error] = co_await server->async_connect(upstream, tuple_token());
  if (connect_error) {
    co_return;
  }
  auto relayed = std::make_shared<tcp::socket>(std::move(client));
  asio::co_spawn(executor, relay(relayed, server), asio::detached);
  asio::co_spawn(executor, relay(server, relayed), asio::detached);

  auto [silent_error, silent] = co_await acceptor.async_accept(tuple_token());
  acceptor.close();
  if (silent_error) {
    co_return;
  }
  std::array<char, 256> buffer{};
  while (true) {
    auto [read_error, read] = co_await silent.async_read_some(asio::buffer(buffer), tuple_token());
    if (read_error) {
      break;
    }
    *received += read;
  }
}

struct Timeline {
  std::optional<std::chrono::steady_clock::time_point> cancelled_at;
  bool connected = false;
  std::optional<Error> error;
};

// Connects through the relay, cancels a long statement, and closes the connection.
asio::awaitable<void> cancel_through(ConnectOptions options, std::shared_ptr<Timeline> timeline) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await Connection::connect(std::move(options));
  if (!connection) {
    timeline->error = connection.error();
    co_return;
  }
  timeline->connected = true;
  auto cancelled = co_await cancelled_script(&*connection, "SELECT pg_sleep(30)", 200ms);
  timeline->cancelled_at = std::chrono::steady_clock::now();
  if (!cancelled) {
    timeline->error = cancelled.error();
  }
  connection->close();
}

} // namespace

TEST_CASE("connection::cancel_request_is_bounded", "[db]") {
  // A cancel request to a peer that takes it and never answers is given up after 5 s.
  const TestDatabase database;
  ConnectOptions options = database.options();
  if (options.socket || options.host.starts_with('/')) {
    SKIP("DATABASE_URL names a socket");
  }
  asio::io_context io;
  tcp::resolver resolver{io};
  const tcp::endpoint upstream =
      *resolver.resolve(options.host, std::to_string(options.port)).begin();
  tcp::acceptor acceptor{io, tcp::endpoint{asio::ip::make_address("127.0.0.1"), 0}};
  options.host = "127.0.0.1";
  options.port = acceptor.local_endpoint().port();
  options.ssl_mode = SslMode::Disable;

  auto received = std::make_shared<std::size_t>(0);
  auto timeline = std::make_shared<Timeline>();
  asio::co_spawn(io, relay_then_ignore(std::move(acceptor), upstream, received), asio::detached);
  asio::co_spawn(io, cancel_through(options, timeline), asio::detached);
  io.run_for(12s);
  const auto finished = std::chrono::steady_clock::now();

  REQUIRE(timeline->connected);
  const auto cancelled_at = timeline->cancelled_at.value_or(finished);
  CHECK(timeline->error.value_or(Error{.kind = ErrorKind::Protocol, .message = ""}).kind ==
        ErrorKind::Io);
  // The silent peer got the 16-byte `CancelRequest`.
  CHECK(*received == 16);
  // Every operation ended: the cancel request was given up, and nothing was left behind.
  CHECK(io.stopped());
  CHECK(finished - cancelled_at < 6500ms);
  CHECK(finished - cancelled_at > 4500ms);
}

TEST_CASE("connection::copy_in_a_script", "[db]") {
  const TestDatabase database;
  Loop loop;
  auto connection = loop.connect(database.options());
  REQUIRE(connection.has_value());
  REQUIRE(loop.script(*connection, "CREATE TABLE t(x int)").has_value());
  const auto failed = loop.script(*connection, "COPY t FROM STDIN");
  REQUIRE(!failed.has_value());
  CHECK(failed.error().kind == ErrorKind::Protocol);
  CHECK(to_string(failed.error()) ==
        "encountered unexpected or invalid data: execute: unexpected message: CopyInResponse "
        "(sqlx_postgres::connection::executor:367)");
  CHECK(!connection->is_clean());
}

namespace {

// Runs `sql` and emits a cancellation after the answer has arrived and its wait has completed, but
// before the coroutine resumes: the cancellation is then recorded only in the coroutine's state.
asio::awaitable<std::expected<void, Error>> cancel_while_resuming(Connection* connection,
                                                                  std::string sql) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  auto signal = std::make_shared<asio::cancellation_signal>();
  auto timer = std::make_shared<asio::steady_timer>(executor, 50ms);
  timer->async_wait([signal, timer, executor](boost::system::error_code) {
    // The statement answers meanwhile; the event loop has not yet seen it.
    std::this_thread::sleep_for(500ms);
    // Queued ahead of the read completion the event loop is about to find.
    asio::post(executor, [signal] { signal->emit(asio::cancellation_type::terminal); });
  });
  auto [thrown, done] = co_await asio::co_spawn(
      executor, execute_script(*connection, std::move(sql)),
      asio::bind_cancellation_slot(signal->slot(), asio::as_tuple(asio::use_awaitable)));
  if (thrown) {
    std::rethrow_exception(thrown);
  }
  co_return done;
}

} // namespace

TEST_CASE("connection::cancel_while_resuming", "[db]") {
  const TestDatabase database;
  Loop loop;
  auto connection = loop.connect(database.options());
  REQUIRE(connection.has_value());
  const auto cancelled = run(loop.io, cancel_while_resuming(&*connection, "SELECT pg_sleep(0.3)"));
  REQUIRE(!cancelled.has_value());
  CHECK(cancelled.error().kind == ErrorKind::Io);
  CHECK(!connection->is_clean());
}
