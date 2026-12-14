// SPDX-License-Identifier: MIT
#pragma once

// Connection settings as sqlx-postgres 0.8.6 reads them: `DATABASE_URL` as `parse_from_url` does,
// the `PG*` environment and the password file as `PgConnectOptions::new` does. `libpq_params` turns
// the result into the libpq keyword and value pairs that start the same session.

#include "eros/store/error.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::store {

// `PgSslMode`.
enum class SslMode : std::uint8_t { Disable, Allow, Prefer, Require, VerifyCa, VerifyFull };

// The settings of `PgConnectOptions` that reach the server or the socket.
struct ConnectOptions {
  // A host name or address, as sqlx holds it: an IPv6 literal keeps its brackets. It is a socket
  // directory when it starts with `/`.
  std::string host;
  std::uint16_t port = 5432;
  std::string username;
  std::optional<std::string> password = std::nullopt;
  // The server's own default is the user name.
  std::optional<std::string> database = std::nullopt;
  SslMode ssl_mode = SslMode::Prefer;
  std::optional<std::string> ssl_root_cert = std::nullopt;
  std::optional<std::string> ssl_client_cert = std::nullopt;
  std::optional<std::string> ssl_client_key = std::nullopt;
  std::optional<std::string> application_name = std::nullopt;
  // `-c key=value` settings and libpq-style switches, space-separated: `PGOPTIONS`, then the URL's.
  std::optional<std::string> options = std::nullopt;
  // A socket directory given apart from the host: a percent-encoded host in the URL that starts
  // with `/`, or `?host=/dir`. It wins over `host`.
  std::optional<std::string> socket = std::nullopt;
};

// `std::env::var(name).ok()`: the value of an environment variable that is set.
using EnvLookup = std::function<std::optional<std::string>(std::string_view)>;

// The process environment, for `parse_url`.
EnvLookup process_environment();

// `PgConnectOptions::from_str(url)`: the URL over the defaults the `PG*` variables give, then the
// password from `PGPASSFILE` or `~/.pgpass` when there is none. A URL sqlx refuses gives
// `ErrorKind::Configuration` with sqlx's text. A query parameter sqlx does not know is ignored.
std::expected<ConnectOptions, Error> parse_url(std::string_view url, const EnvLookup& env);

// The libpq keyword and value pairs for `PQconnectStartParams` with `expand_dbname` 0, in the order
// they should be passed. They start the session sqlx starts, and leave libpq nothing to look up in
// its own environment, service file or password file.
//
// Left to the process environment, because no non-empty value is neutral for them: `PGSERVICE`
// (an empty `service` is "not given"), `PGHOSTADDR`, `PGSSLCRL`, `PGSSLCRLDIR`, `PGREQUIREPEER`,
// `PGREQUIREAUTH`; and libpq's session variables `PGTZ`, `PGDATESTYLE` and `PGGEQO`, which it sends
// as startup parameters that override the `options` below.
std::vector<std::pair<std::string, std::string>> libpq_params(const ConnectOptions& options);

} // namespace eros::store
