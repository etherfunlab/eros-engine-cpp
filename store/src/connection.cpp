// SPDX-License-Identifier: MIT
// `PgConnection` of sqlx-postgres 0.8.6 over libpq 18 in non-blocking mode: each step waits on the
// socket's readiness through Asio, so a connection holds no thread while the server works.

#include "eros/store/connection.hpp"

#include "connection_internal.hpp"
#include "eros/store/error.hpp"
#include "eros/store/options.hpp"
#include "lookup.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/posix/descriptor_base.hpp>
#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/error_code.hpp>

#include <fcntl.h>
#include <libpq-fe.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <expected>
#include <iterator>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace eros::store {

namespace asio = boost::asio;
using WaitType = asio::posix::descriptor_base::wait_type;

namespace detail {

std::string os_error_text(int code) {
  std::string text = std::generic_category().message(code);
  text += " (os error ";
  text += std::to_string(code);
  text += ')';
  return text;
}

Error cancelled_error() {
  return Error{.kind = ErrorKind::Io, .message = os_error_text(ECANCELED)};
}

} // namespace detail

namespace {

using detail::cancelled_error;
using detail::os_error_text;

// Completions as a tuple holding the error, so that a failed operation does not throw.
auto token() { return asio::as_tuple(asio::use_awaitable); }

// The error number whose `strerror` text is `text`: libpq writes a socket's error as that text.
std::optional<int> errno_of(std::string_view text) {
  constexpr int LAST_ERRNO = 255;
  for (int code = 1; code <= LAST_ERRNO; ++code) {
    if (std::generic_category().message(code) == text) {
      return code;
    }
  }
  return std::nullopt;
}

Error io_error(std::string message) {
  return Error{.kind = ErrorKind::Io, .message = std::move(message)};
}

// Points `socket` at a duplicate of `fd`, closing the duplicate it held. libpq may have closed and
// reopened its socket since, under the same number or another.
std::optional<Error> watch(asio::posix::stream_descriptor* socket, int fd) {
  boost::system::error_code ignored;
  std::ignore = socket->close(ignored);
  if (fd < 0) {
    return io_error(os_error_text(EBADF));
  }
  const int duplicate = ::fcntl(fd, F_DUPFD_CLOEXEC, 0);
  if (duplicate < 0) {
    return io_error(os_error_text(errno));
  }
  boost::system::error_code error;
  std::ignore = socket->assign(duplicate, error);
  if (error) {
    ::close(duplicate);
    return io_error(os_error_text(error.value()));
  }
  return std::nullopt;
}

WaitType wait_type_for(PostgresPollingStatusType status) {
  return status == PGRES_POLLING_READING ? WaitType::wait_read : WaitType::wait_write;
}

// A cancel request on a connection of its own, as `PQcancelCreate` made it.
struct CancelRequest {
  CancelRequest(const asio::any_io_executor& executor, PGcancelConn* cancel)
      : socket(executor), cancel(cancel) {}
  CancelRequest(const CancelRequest&) = delete;
  CancelRequest& operator=(const CancelRequest&) = delete;
  CancelRequest(CancelRequest&&) = delete;
  CancelRequest& operator=(CancelRequest&&) = delete;
  ~CancelRequest() { PQcancelFinish(cancel); }

  asio::posix::stream_descriptor socket;
  PGcancelConn* cancel;
};

// How long a cancel request may take, from its connect to the server closing it.
constexpr std::chrono::seconds CANCEL_BOUND{5};

// `PQcancelStart`, then `PQcancelPoll` as the socket becomes ready, until the server has the
// request. Nothing waits for it: whatever the outcome, the connection is not used again. libpq
// enforces `connect_timeout` only when it blocks, so the bound is the caller's `cancel_after`.
asio::awaitable<void> send_cancel(std::unique_ptr<CancelRequest> request) {
  if (PQcancelStart(request->cancel) == 0) {
    co_return;
  }
  PostgresPollingStatusType status = PGRES_POLLING_WRITING;
  while (status == PGRES_POLLING_READING || status == PGRES_POLLING_WRITING) {
    if (watch(&request->socket, PQcancelSocket(request->cancel))) {
      co_return;
    }
    auto [error] = co_await request->socket.async_wait(wait_type_for(status), token());
    if (error) {
      co_return;
    }
    status = PQcancelPoll(request->cancel);
  }
}

// Gives up the operation under way: the server is asked to cancel what it runs, and the
// connection is left dirty.
Error abandon(detail::ConnectionState* state) {
  state->dirty = true;
  PGcancelConn* cancel = PQcancelCreate(state->conn);
  if (cancel != nullptr) {
    // On a strand of its own: `cancel_after` is safe only when its timer and the operation it
    // bounds complete on one strand.
    const auto strand = asio::make_strand(state->socket.get_executor());
    auto request = std::make_unique<CancelRequest>(strand, cancel);
    if (PQcancelStatus(cancel) != CONNECTION_BAD) {
      asio::co_spawn(strand, send_cancel(std::move(request)),
                     asio::cancel_after(CANCEL_BOUND, asio::detached));
    }
  }
  return cancelled_error();
}

// Waits until the socket is ready for `type`. A cancelled wait abandons the operation.
asio::awaitable<std::optional<Error>> wait(detail::ConnectionState* state, WaitType type) {
  auto [error] = co_await state->socket.async_wait(type, token());
  // A cancellation that arrived after the wait completed is recorded only in the coroutine's
  // state; Asio would throw it at the next `co_await`.
  const auto cancellation = co_await asio::this_coro::cancellation_state;
  if (!error && cancellation.cancelled() == asio::cancellation_type::none) {
    co_return std::nullopt;
  }
  if (!error || error == asio::error::operation_aborted) {
    co_return abandon(state);
  }
  state->dirty = true;
  co_return io_error(os_error_text(error.value()));
}

// Waits until the socket is readable or writable, whichever comes first: true for readable. A
// cancelled wait abandons the operation.
asio::awaitable<std::expected<bool, Error>> wait_either(detail::ConnectionState* state) {
  auto [order, read_error, write_error] =
      co_await asio::experimental::make_parallel_group(
          state->socket.async_wait(WaitType::wait_read, asio::deferred),
          state->socket.async_wait(WaitType::wait_write, asio::deferred))
          .async_wait(asio::experimental::wait_for_one(), asio::use_awaitable);
  const bool readable = order[0] == 0;
  const boost::system::error_code error = readable ? read_error : write_error;
  const auto cancellation = co_await asio::this_coro::cancellation_state;
  if (!error && cancellation.cancelled() == asio::cancellation_type::none) {
    co_return readable;
  }
  if (!error || error == asio::error::operation_aborted) {
    co_return std::unexpected(abandon(state));
  }
  state->dirty = true;
  co_return std::unexpected(io_error(os_error_text(error.value())));
}

std::string_view first_line(std::string_view text) { return text.substr(0, text.find('\n')); }

std::string_view without_trailing_newlines(std::string_view text) {
  while (text.ends_with('\n')) {
    text.remove_suffix(1);
  }
  return text;
}

// libpq's message for a failure it detected itself, as sqlx reports the same failure. `connecting`
// tells a failure while the connection is made from one after.
Error classify(std::string_view message, bool connecting) {
  const std::string_view text = without_trailing_newlines(message);
  const std::string_view line = first_line(text);
  // sqlx reads each message's 5-byte header first; the end of the stream there is its
  // `UnexpectedEof`.
  if (line == "server closed the connection unexpectedly") {
    return io_error("expected to read 5 bytes, got 0 bytes at EOF");
  }
  if (line == "server does not support SSL, but SSL was required") {
    return Error{.kind = ErrorKind::Tls, .message = "server does not support TLS"};
  }
  // A socket's error, alone (`Connection refused`) or after what failed (`could not receive data
  // from server: Connection reset by peer`): `io::Error` from the system's error number.
  std::optional<int> code = errno_of(line);
  if (!code) {
    if (const auto colon = line.rfind(": "); colon != std::string_view::npos) {
      code = errno_of(line.substr(colon + 2));
    }
  }
  if (code) {
    return io_error(os_error_text(*code));
  }
  const bool tls = line.contains("SSL") || line.contains("certificate");
  if (tls) {
    // Once connected, rustls's failures reach sqlx as I/O errors.
    return Error{.kind = connecting ? ErrorKind::Tls : ErrorKind::Io, .message = std::string(line)};
  }
  return Error{.kind = ErrorKind::Protocol, .message = std::string(line)};
}

bool is_server_error(std::string_view text) {
  return text.starts_with("ERROR:  ") || text.starts_with("FATAL:  ") ||
         text.starts_with("PANIC:  ");
}

// A server's error as libpq writes it with `PQERRORS_VERBOSE`: `SEVERITY:  SQLSTATE: message`, then
// one line per field, `LABEL:  value`.
Error parse_server_error(std::string_view text) {
  DatabaseError error;
  const std::string_view line = first_line(text);
  const auto severity_end = line.find(":  ");
  error.severity = std::string(line.substr(0, severity_end));
  std::string_view rest = line.substr(severity_end + 3);
  constexpr std::size_t SQLSTATE_SIZE = 5;
  if (rest.size() > SQLSTATE_SIZE + 1 && rest.substr(SQLSTATE_SIZE, 2) == ": ") {
    error.code = std::string(rest.substr(0, SQLSTATE_SIZE));
    rest.remove_prefix(SQLSTATE_SIZE + 2);
  }
  error.message = std::string(rest);

  using Field = std::pair<std::string_view, std::optional<std::string>*>;
  const std::array fields{
      Field{"DETAIL:  ", &error.detail},
      Field{"HINT:  ", &error.hint},
      Field{"TABLE NAME:  ", &error.table},
      Field{"COLUMN NAME:  ", &error.column},
      Field{"CONSTRAINT NAME:  ", &error.constraint},
  };
  constexpr std::array<std::string_view, 6> IGNORED{
      "SCHEMA NAME:  ", "DATATYPE NAME:  ", "LOCATION:  ", "QUERY:  ", "CONTEXT:  ", "STATEMENT:  ",
  };
  // The field a line without a label continues; the message itself to begin with.
  std::string* current = &error.message;
  std::string_view lines = text.substr(line.size());
  while (!lines.empty()) {
    lines.remove_prefix(1);
    const std::string_view next = first_line(lines);
    lines.remove_prefix(next.size());
    bool labelled = false;
    for (const auto& [label, field] : fields) {
      if (next.starts_with(label)) {
        *field = std::string(next.substr(label.size()));
        current = &**field;
        labelled = true;
      }
    }
    for (const std::string_view label : IGNORED) {
      if (next.starts_with(label)) {
        current = nullptr;
        labelled = true;
      }
    }
    if (!labelled && current != nullptr) {
      *current += '\n';
      *current += next;
    }
  }
  std::string message = error.message;
  return Error{
      .kind = ErrorKind::Database,
      .message = std::move(message),
      .database = std::move(error),
  };
}

std::optional<std::string> field_of(const PGresult* result, int field) {
  const char* value = PQresultErrorField(result, field);
  if (value == nullptr) {
    return std::nullopt;
  }
  return std::string(value);
}

using Params = std::vector<std::pair<std::string, std::string>>;

// tokio's `TcpStream::connect((host, port))`: a host name is resolved on a thread of its own, and
// libpq gets every address in the resolver's order as `hostaddr`, with the name repeated as `host`
// for TLS, which tries each in turn as tokio does. A socket path or an IP literal is left as it is.
asio::awaitable<std::expected<Params, Error>> with_addresses(Params params) {
  const auto host = std::ranges::find(params, "host", &Params::value_type::first);
  boost::system::error_code not_ip;
  std::ignore = asio::ip::make_address(host->second, not_ip);
  if (host->second.starts_with('/') || !not_ip) {
    co_return params;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  auto found = co_await detail::lookup_on_thread(
      executor, [name = host->second] { return detail::system_lookup(name); });
  if (!found) {
    co_return std::unexpected(std::move(found.error()));
  }
  if (found->empty()) {
    co_return std::unexpected(io_error("could not resolve to any address"));
  }
  std::string names;
  std::string addresses;
  for (const std::string& address : *found) {
    names += (names.empty() ? "" : ",") + host->second;
    addresses += (addresses.empty() ? "" : ",") + address;
  }
  host->second = std::move(names);
  params.emplace_back("hostaddr", std::move(addresses));
  co_return params;
}

// libpq reads each setting as a C string, which a NUL would cut short: a different database, user
// or password. sqlx writes the NUL into its startup message, where the server misreads it; there is
// no sqlx text for it, so the refusal is Rust's for a NUL in a C string, `NulError`.
std::optional<Error> refuse_nul_setting(const Params& params) {
  for (const auto& [keyword, value] : params) {
    if (const auto at = value.find('\0'); at != std::string::npos) {
      return Error{
          .kind = ErrorKind::Configuration,
          .message = "nul byte found in provided data at position: " + std::to_string(at),
      };
    }
  }
  return std::nullopt;
}

// A socket directory whose path holds a comma, which libpq would read as a list of hosts and try
// one after another: sqlx's `UnixStream::connect` to the one path `<dir>/.s.PGSQL.<port>`. Its
// failure is the answer; a socket that accepts is refused, since libpq cannot reach it.
std::optional<Error> socket_directory_with_comma(const Params& params) {
  const auto setting = [&params](std::string_view keyword) -> const std::string& {
    return std::ranges::find(params, keyword, &Params::value_type::first)->second;
  };
  const std::string& directory = setting("host");
  if (!directory.starts_with('/') || !directory.contains(',')) {
    return std::nullopt;
  }
  const std::string path =
      directory + (directory.ends_with('/') ? "" : "/") + ".s.PGSQL." + setting("port");
  sockaddr_un address{};
  // std's `SocketAddr::from_pathname`.
  if (path.size() >= sizeof address.sun_path) {
    return io_error("path must be shorter than SUN_LEN");
  }
  address.sun_family = AF_UNIX;
  std::ranges::copy(path, std::begin(address.sun_path));
  const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) {
    return io_error(os_error_text(errno));
  }
  // A new socket has no other status flag.
  ::fcntl(fd, F_SETFL, O_NONBLOCK);
  const int connected = ::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address);
  const int reason = errno;
  ::close(fd);
  if (connected != 0) {
    return io_error(os_error_text(reason));
  }
  return Error{
      .kind = ErrorKind::Configuration,
      .message =
          "libpq cannot connect to a socket directory whose path holds a comma: " + directory,
  };
}

// sqlx sends the server's notices to its log; there is no log here yet.
void ignore_notice(void* /*argument*/, const char* /*message*/) {}

} // namespace

namespace detail {

ConnectionState::~ConnectionState() {
  if (conn != nullptr) {
    PQfinish(conn);
  }
}

asio::awaitable<std::optional<Error>> flush(ConnectionState* state) {
  while (true) {
    const int flushed = PQflush(state->conn);
    if (flushed == 0) {
      co_return std::nullopt;
    }
    if (flushed < 0) {
      state->dirty = true;
      co_return libpq_error(PQerrorMessage(state->conn));
    }
    // The server may be sending meanwhile, a notice or an early error, and stop reading until we
    // read it; libpq asks for both directions to be watched.
    auto readable = co_await wait_either(state);
    if (!readable) {
      co_return std::move(readable.error());
    }
    if (*readable && PQconsumeInput(state->conn) == 0) {
      state->dirty = true;
      co_return libpq_error(PQerrorMessage(state->conn));
    }
  }
}

asio::awaitable<std::expected<Result, Error>> next_result(ConnectionState* state) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.NullDereference)
  while (PQisBusy(state->conn) != 0) {
    if (auto failed = co_await wait(state, WaitType::wait_read)) {
      co_return std::unexpected(std::move(*failed));
    }
    // What arrived before a failure is still parsed: a server's last error comes first.
    if (PQconsumeInput(state->conn) == 0 && PQisBusy(state->conn) != 0) {
      state->dirty = true;
      co_return std::unexpected(libpq_error(PQerrorMessage(state->conn)));
    }
  }
  co_return Result{PQgetResult(state->conn)};
}

Error result_error(const PGresult* result) {
  auto code = field_of(result, PG_DIAG_SQLSTATE);
  if (!code) {
    return libpq_error(PQresultErrorMessage(result));
  }
  DatabaseError error{
      .code = std::move(*code),
      .message = field_of(result, PG_DIAG_MESSAGE_PRIMARY).value_or(""),
      .detail = field_of(result, PG_DIAG_MESSAGE_DETAIL),
      .hint = field_of(result, PG_DIAG_MESSAGE_HINT),
      .constraint = field_of(result, PG_DIAG_CONSTRAINT_NAME),
      .table = field_of(result, PG_DIAG_TABLE_NAME),
      .column = field_of(result, PG_DIAG_COLUMN_NAME),
      .severity = field_of(result, PG_DIAG_SEVERITY_NONLOCALIZED).value_or(""),
  };
  std::string message = error.message;
  return Error{
      .kind = ErrorKind::Database,
      .message = std::move(message),
      .database = std::move(error),
  };
}

Error libpq_error(std::string_view message) { return classify(message, false); }

Error connect_error(std::string_view message) {
  // libpq reports every address it tried, each from the start of a line; tokio's connect returns
  // the last address's error.
  constexpr std::string_view ATTEMPT = "connection to server ";
  std::size_t last = 0;
  std::size_t at = 0;
  while (at < message.size()) {
    const std::string_view from = message.substr(at);
    if (from.starts_with(ATTEMPT)) {
      last = at;
    }
    const std::size_t newline = message.find('\n', at);
    if (newline == std::string_view::npos) {
      break;
    }
    at = newline + 1;
  }
  std::string_view attempt = message.substr(last);
  if (attempt.starts_with(ATTEMPT)) {
    constexpr std::string_view FAILED = "failed: ";
    if (const auto at = attempt.find(FAILED); at != std::string_view::npos) {
      attempt.remove_prefix(at + FAILED.size());
    }
  }
  attempt = without_trailing_newlines(attempt);
  if (is_server_error(attempt)) {
    return parse_server_error(attempt);
  }
  return classify(attempt, true);
}

// `err_protocol!` appends ` ({module_path!()}:{line!()})` of the place that raised it.
Error too_many_arguments(std::size_t count) {
  return Error{
      .kind = ErrorKind::Protocol,
      .message = "PgConnection::run(): too many arguments for query: " + std::to_string(count) +
                 " (sqlx_postgres::connection::executor:220)",
  };
}

Error unexpected_copy(ExecStatusType status) {
  // `{:?}` of the backend message that starts a `COPY`.
  std::string_view format = "CopyBothResponse";
  if (status == PGRES_COPY_IN) {
    format = "CopyInResponse";
  } else if (status == PGRES_COPY_OUT) {
    format = "CopyOutResponse";
  }
  return Error{
      .kind = ErrorKind::Protocol,
      .message = "execute: unexpected message: " + std::string(format) +
                 " (sqlx_postgres::connection::executor:367)",
  };
}

} // namespace detail

Connection::Connection() = default;
Connection::Connection(std::unique_ptr<detail::ConnectionState> state) : state_(std::move(state)) {}
Connection::Connection(Connection&& other) noexcept = default;
Connection& Connection::operator=(Connection&& other) noexcept = default;
Connection::~Connection() = default;

bool Connection::is_clean() const {
  return state_ != nullptr && !state_->dirty && PQstatus(state_->conn) == CONNECTION_OK &&
         PQtransactionStatus(state_->conn) == PQTRANS_IDLE;
}

void Connection::close() { state_.reset(); }

asio::awaitable<std::expected<Connection, Error>> Connection::connect(ConnectOptions options) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  auto settings = libpq_params(options);
  if (auto refused = refuse_nul_setting(settings)) {
    co_return std::unexpected(std::move(*refused));
  }
  if (auto failed = socket_directory_with_comma(settings)) {
    co_return std::unexpected(std::move(*failed));
  }
  auto resolved = co_await with_addresses(std::move(settings));
  if (!resolved) {
    co_return std::unexpected(std::move(resolved.error()));
  }
  const auto params = std::move(*resolved);
  std::vector<const char*> keywords;
  std::vector<const char*> values;
  for (const auto& [keyword, value] : params) {
    keywords.push_back(keyword.c_str());
    values.push_back(value.c_str());
  }
  keywords.push_back(nullptr);
  values.push_back(nullptr);

  auto state = std::make_unique<detail::ConnectionState>(executor);
  state->conn = PQconnectStartParams(keywords.data(), values.data(), 0);
  if (state->conn == nullptr) {
    throw std::bad_alloc();
  }
  PQsetNoticeProcessor(state->conn, ignore_notice, nullptr);
  // A server's error while connecting reaches us only as text; verbose text carries its SQLSTATE.
  PQsetErrorVerbosity(state->conn, PQERRORS_VERBOSE);

  // `PQconnectPoll` as libpq documents it: start as if it had asked to write. Each step may move to
  // another socket, so each wait watches the current one.
  PostgresPollingStatusType status =
      PQstatus(state->conn) == CONNECTION_BAD ? PGRES_POLLING_FAILED : PGRES_POLLING_WRITING;
  while (status == PGRES_POLLING_READING || status == PGRES_POLLING_WRITING) {
    if (auto failed = watch(&state->socket, PQsocket(state->conn))) {
      co_return std::unexpected(std::move(*failed));
    }
    auto [error] = co_await state->socket.async_wait(wait_type_for(status), token());
    const auto cancellation = co_await asio::this_coro::cancellation_state;
    if (error == asio::error::operation_aborted ||
        cancellation.cancelled() != asio::cancellation_type::none) {
      co_return std::unexpected(cancelled_error());
    }
    if (error) {
      co_return std::unexpected(io_error(os_error_text(error.value())));
    }
    status = PQconnectPoll(state->conn);
  }
  if (status == PGRES_POLLING_FAILED) {
    co_return std::unexpected(detail::connect_error(PQerrorMessage(state->conn)));
  }
  PQsetErrorVerbosity(state->conn, PQERRORS_DEFAULT);
  if (PQsetnonblocking(state->conn, 1) != 0) {
    co_return std::unexpected(detail::libpq_error(PQerrorMessage(state->conn)));
  }
  if (auto failed = watch(&state->socket, PQsocket(state->conn))) {
    co_return std::unexpected(std::move(*failed));
  }
  co_return Connection{std::move(state)};
}

asio::awaitable<Error> detail::refuse_nul(Connection* connection, std::string message) {
  if (PQtransactionStatus(ConnectionAccess::state(*connection)->conn) == PQTRANS_INTRANS) {
    auto aborted = co_await execute_script(*connection, "SELECT 1/0");
    if (!aborted && aborted.error().database.value_or(DatabaseError{}).code != "22012") {
      co_return std::move(aborted.error());
    }
  }
  DatabaseError database;
  database.code = "08P01";
  database.message = message;
  database.severity = "ERROR";
  co_return Error{
      .kind = ErrorKind::Database,
      .message = std::move(message),
      .database = std::move(database),
  };
}

asio::awaitable<std::expected<void, Error>> execute_script(Connection& connection,
                                                           std::string sql) {
  detail::ConnectionState* state = detail::ConnectionAccess::state(connection);
  // The server reads the query up to the NUL and finds bytes left in the message.
  if (sql.contains('\0')) {
    co_return std::unexpected(co_await detail::refuse_nul(&connection, "invalid message format"));
  }
  if (PQsendQuery(state->conn, sql.c_str()) == 0) {
    state->dirty = true;
    co_return std::unexpected(detail::libpq_error(PQerrorMessage(state->conn)));
  }
  if (auto failed = co_await detail::flush(state)) {
    co_return std::unexpected(std::move(*failed));
  }
  // Every result is read, so that none is left for the next user; the first error is the answer.
  std::optional<Error> first_error;
  while (true) {
    auto result = co_await detail::next_result(state);
    if (!result) {
      co_return std::unexpected(first_error ? std::move(*first_error) : std::move(result.error()));
    }
    if (!*result) {
      break;
    }
    const ExecStatusType status = PQresultStatus(result->get());
    if (status == PGRES_FATAL_ERROR && !first_error) {
      first_error = detail::result_error(result->get());
    }
    if (status == PGRES_COPY_IN || status == PGRES_COPY_OUT || status == PGRES_COPY_BOTH) {
      // sqlx's `execute` has no answer to a `COPY`, and the connection is left in it.
      state->dirty = true;
      co_return std::unexpected(detail::unexpected_copy(status));
    }
  }
  if (first_error) {
    co_return std::unexpected(std::move(*first_error));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<void, Error>> begin(Connection& connection) {
  auto begun = co_await execute_script(connection, "BEGIN");
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  // `PgConnection::in_transaction`: in a transaction, and not a failed one.
  if (PQtransactionStatus(detail::ConnectionAccess::state(connection)->conn) != PQTRANS_INTRANS) {
    co_return std::unexpected(Error{.kind = ErrorKind::BeginFailed, .message = {}});
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<void, Error>> commit(Connection& connection) {
  co_return co_await execute_script(connection, "COMMIT");
}

asio::awaitable<std::expected<void, Error>> rollback(Connection& connection) {
  co_return co_await execute_script(connection, "ROLLBACK");
}

asio::awaitable<std::expected<void, Error>> ping(Connection& connection) {
  detail::ConnectionState* state = detail::ConnectionAccess::state(connection);
  // libpq sends a lone `Sync` only in pipeline mode.
  if (PQenterPipelineMode(state->conn) == 0 || PQsendPipelineSync(state->conn) == 0) {
    state->dirty = true;
    co_return std::unexpected(detail::libpq_error(PQerrorMessage(state->conn)));
  }
  if (auto failed = co_await detail::flush(state)) {
    co_return std::unexpected(std::move(*failed));
  }
  std::optional<Error> first_error;
  while (true) {
    auto result = co_await detail::next_result(state);
    if (!result) {
      co_return std::unexpected(first_error ? std::move(*first_error) : std::move(result.error()));
    }
    // The `Sync`'s own result ends the round; no null follows it.
    if (*result && PQresultStatus(result->get()) == PGRES_PIPELINE_SYNC) {
      break;
    }
    if (!*result && PQstatus(state->conn) == CONNECTION_BAD) {
      state->dirty = true;
      co_return std::unexpected(first_error ? std::move(*first_error)
                                            : detail::libpq_error(PQerrorMessage(state->conn)));
    }
    if (*result && PQresultStatus(result->get()) == PGRES_FATAL_ERROR && !first_error) {
      first_error = detail::result_error(result->get());
    }
  }
  if (PQexitPipelineMode(state->conn) == 0) {
    state->dirty = true;
    co_return std::unexpected(first_error ? std::move(*first_error)
                                          : detail::libpq_error(PQerrorMessage(state->conn)));
  }
  if (first_error) {
    co_return std::unexpected(std::move(*first_error));
  }
  co_return std::expected<void, Error>{};
}

} // namespace eros::store
