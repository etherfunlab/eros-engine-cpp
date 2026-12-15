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

// `std::env::var_os(name)`: the bytes of an environment variable that is set. `parse_url` reads the
// `PG*` variables sqlx reads with `std::env::var(name).ok()` through it, and takes a value that is
// not UTF-8 as unset; `PGPASSFILE` and `HOME`, which sqlx reads with `var_os`, it takes as they
// are.
using EnvLookup = std::function<std::optional<std::string>(std::string_view)>;

// The process environment, for `parse_url`. It reads with `getenv`, so it must not run while
// another thread calls `setenv` or `unsetenv`, `clear_libpq_environment` included.
EnvLookup process_environment();

// `PgConnectOptions::from_str(url)`: the URL over the defaults the `PG*` variables give, then the
// password from `PGPASSFILE` or `~/.pgpass` when there is none. A URL sqlx refuses gives
// `ErrorKind::Configuration` with sqlx's text. A query parameter sqlx does not know is ignored.
//
// libpq reads certificates and keys from files only. sqlx takes an environment value
// (`PGSSLROOTCERT`, `PGSSLCERT`, `PGSSLKEY`) that starts with `-----BEGIN` and ends with `-----`,
// white space aside, as PEM text; here that text is written to a file, readable by its owner only,
// in the directory `std::filesystem::temp_directory_path()` gives, and the field holds the file's
// name. There is one file per distinct text; the files are removed when the process ends normally,
// or by `remove_pem_files`. A URL value
// (`sslrootcert`, `sslcert`, `sslkey` and their aliases) is always a file name, as in sqlx. When
// the file cannot be written the result is a `Configuration` error.
std::expected<ConnectOptions, Error> parse_url(std::string_view url, const EnvLookup& env);

// The libpq keyword and value pairs for `PQconnectStartParams` with `expand_dbname` 0, in the order
// they should be passed. They start the session sqlx starts, and leave libpq nothing to look up in
// its own environment, service file or password file, once `clear_libpq_environment` has run. The
// keywords `min_protocol_version` and `max_protocol_version` need libpq 18.
//
// Where a value is empty libpq reads its environment variable, so `service` (passed empty: no
// non-empty value is neutral) and the other keywords that have no neutral value are covered by
// `clear_libpq_environment` alone.
std::vector<std::pair<std::string, std::string>> libpq_params(const ConnectOptions& options);

// Removes from the process environment every variable libpq reads that sqlx 0.8.6 does not
// (`PGTZ`, `PGDATESTYLE`, `PGGEQO`, `PGSERVICE`, `PGSERVICEFILE`, `PGSSLCRL`, `PGREQUIREAUTH` and
// the rest), so that libpq applies nothing on top of `libpq_params`: its session variables are sent
// as startup parameters that override the `options` of `libpq_params`. The variables sqlx reads
// stay; `take_environment` takes those out as well.
//
// It calls `unsetenv`: call it once, before any thread starts.
void clear_libpq_environment();

// The environment for `parse_url`, with every `PG*` variable libpq reads taken out of the process.
// Each variable sqlx reads (`PGHOST`, `PGHOSTADDR`, `PGPASSWORD`, `PGPASSFILE` and the rest) is
// read once and unset, and `clear_libpq_environment` removes the others. The lookup answers those
// variables with the values they had, and reads any other name from the process when asked.
//
// libpq reads a variable for a keyword it is not given, or given empty. Where sqlx and libpq read
// the same variable that would apply it twice: `PGHOSTADDR` makes libpq connect to that address
// whatever host the URL names, and with `?password=` (empty, which `libpq_params` leaves out),
// `PGAPPNAME` under `?application_name=`, or `PGSSLCERT` under `?sslcert=`, libpq would restore the
// value the URL replaced. With the variables gone, libpq has nothing to fall back on.
//
// It calls `unsetenv`: call it once, before any thread starts.
EnvLookup take_environment();

// Removes the files `parse_url` has written for PEM text; a later `parse_url` writes them again.
void remove_pem_files();

} // namespace eros::store
