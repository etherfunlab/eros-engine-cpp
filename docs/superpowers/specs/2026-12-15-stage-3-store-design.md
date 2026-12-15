# Stage 3: `store` — design

This stage builds the Postgres layer of eros-engine-cpp: connections, the pool, the query interface and `migrate`. It follows the overall design (`2026-12-13-eros-engine-cpp-0-1-design.md`) and settles what that document leaves to a stage spec. The stage is done when `migrate` produces a database that the Rust server accepts, and the reverse.

## Intent

Every later stage reads and writes Postgres through this layer. Three properties matter more than anything else, because a wrong choice in any of them shows up in every route:
- Rows read and written the same way as upstream.
- A session configured the same way as upstream's.
- A pool that behaves the same under load.

`migrate` is the first command that touches a real database. A database migrated by either server must stay usable by the other.

## Scope

**In scope:**
- **Connection settings.** The `DATABASE_URL` forms upstream accepts, the environment defaults sqlx reads, and the session sqlx starts.
- **Connections** on the event loop: libpq in non-blocking mode, its socket watched by Asio.
- **The pool**, with upstream's settings.
- **A query interface:**
  - parameterised statements;
  - simple-protocol scripts;
  - transactions;
  - reading result rows into the C++ value types of `core`: UUID, timestamps, JSON, numbers, text, byte strings, arrays and `vector`.
- **Migrations:**
  - the carried migration files, embedded in the executable;
  - sqlx's bookkeeping, reproduced exactly;
  - upstream's collapse of pre-baseline history;
  - the `migrate` subcommand.
- **Interop check:** a CI job proving each server accepts a database the other migrated.

**Moved to later stages:** the repository modules (chat, memory, affinity and the rest). Each is ported in stage 4 or 5 together with the first route or pipeline that uses it. That is also where the differential suite first exercises it, by comparing tables after each scenario. Porting them here would mean porting 48,000 lines that nothing can yet call, and that no test yet compares.

## Connection settings

The rule: the same `DATABASE_URL` and the same `PG*` environment give the same session as sqlx-postgres 0.8.6, the version upstream's lock file pins.

- **URL.** The URL grammar is the one in sqlx-postgres 0.8.6's `options/parse.rs`, which is the authority:
  - host, port, user and password, percent-decoded;
  - the database name;
  - every query parameter and alias it reads, with the same effect;
  - sqlx ignores unknown query parameters, and so does the port.

  The port parses the URL itself and hands libpq keyword and value pairs, never the URL. libpq's own URL rules differ: it refuses unknown parameters, for one.
- **Environment defaults.** Where the URL is silent, the port uses the defaults that `PgConnectOptions::new` in `options/mod.rs` reads from the `PG*` variables, in the same order of precedence. That includes `PGHOSTADDR` before `PGHOST`, and the operating-system user name when `PGUSER` is unset. sqlx reads the password file itself (`PGPASSFILE`, else `~/.pgpass`) when no password is given, and the port does the same. libpq must not add its own environment, service file or password file on top. The port passes every setting explicitly, and turns off libpq's own password-file lookup. A few `PG*` variables have no neutral libpq value: `PGTZ`, `PGDATESTYLE` and `PGGEQO` become startup parameters that override sqlx's session, and `PGSERVICE` names a service-file entry. The variables both read are no safer: libpq reads its variable for any keyword it is given empty, so `?password=` would bring back the `PGPASSWORD` the URL replaced, and `PGHOSTADDR` would override the host the URL names. The executable therefore reads the variables sqlx reads once, before it starts any thread, and then removes every variable libpq reads from the process.
- **A NUL in a setting** (a percent-encoded `%00` in the database, user, password, `options` and the rest) is refused before connecting, with a `Configuration` error carrying Rust's `NulError` text. libpq reads each setting as a C string and would connect with what comes before the NUL, a different database or user; sqlx writes the NUL into its startup message, where the server misreads the rest, and has no text of its own for it.
- **A socket directory whose path holds a comma** would be a list of hosts to libpq, which tries each in turn. The port tries the one path sqlx tries, `<dir>/.s.PGSQL.<port>`, and reports its failure as sqlx does. One known difference: when a server does listen there, libpq cannot reach it, and the port refuses it with a `Configuration` error where sqlx connects.
- **Explicitly empty values.** libpq reads an empty keyword as unset. With `?user=` it uses the operating-system user name, with `?host=` its default socket, and with `?password=` it refuses to send an empty password when the server asks for one (`fe_sendauth: no password supplied`). sqlx sends the empty values as they are.
- **TLS** follows `sslmode` with sqlx's default, `prefer`. Below `verify-ca` sqlx accepts any server certificate, so the port gives libpq a root certificate path that cannot exist there: libpq would otherwise verify the chain whenever a root file exists, its default `~/.postgresql/root.crt` included, and under `prefer` fall back to plaintext when that fails. One known difference remains: under `verify-ca` or `verify-full` with no `sslrootcert`, sqlx trusts its bundled web PKI roots, while libpq trusts only `~/.postgresql/root.crt` and fails when that file is missing. The release image (stage 6) carries a CA bundle, and `verify-full` then uses it. Under `prefer`, a server that accepts the SSL request and then fails the TLS handshake gets a second, plaintext attempt from libpq; sqlx reports the TLS error instead.
- **Session.** Every connection starts with the startup parameters sqlx sends: `DateStyle=ISO, MDY`, `client_encoding=UTF8`, `TimeZone=UTC` and `extra_float_digits=2`, then `application_name` and `options` when they are set. These change what SQL computes (`now()::date`, text casts of floats), so they belong to the equivalence rule, not to style. libpq sends only the startup parameters it knows. The port therefore sends these settings as `-c` switches inside `options`, after the user's own `options`, and the session they produce is the same. One known difference: a connection pooler that refuses the `options` startup parameter refuses the port, while it accepts sqlx when no `options` is set. Talking to Postgres directly, as the differential suite does, the two are the same.

## Connections on the event loop

- One `PGconn` per pooled connection:
  - set non-blocking;
  - connected with `PQconnectStartParams` and `PQconnectPoll`;
  - queries sent with `PQsendQueryParams`, or with `PQsendQuery` for scripts;
  - results read with `PQconsumeInput` and `PQisBusy`;
  - the coroutine waits on the socket's readiness through an Asio descriptor. The descriptor never closes the socket; libpq owns it.
- **Parameters** go in sqlx's types:
  - text, integers, floats, booleans, UUID, timestamptz, JSON and jsonb, byte strings, arrays, `vector`;
  - each bound with the OID sqlx binds it with, so overload resolution and implicit casts in the carried SQL pick the same function on both sides;
  - SQL text is carried verbatim from upstream.
- **Statements are unnamed.** sqlx prepares each query as a named, cached statement (`sqlx_s_1`, …). `PQsendQueryParams` uses the unnamed one. Two known differences follow, and upstream's queries reach neither. A server error that names the statement, such as a bind count mismatch, says `prepared statement ""` where sqlx's says `"sqlx_s_1"`. And sqlx can fail with `cached plan must not change result type` after DDL alters a table it has cached a statement for; the port never does.
- **Results:** read in a format chosen by the builder, provided every value reads exactly as sqlx reads it. Binary format for floats and timestamps avoids text-format rounding.
- **Type lookups run after execution.** A column type sqlx does not know (a domain, an array of a custom type, `vector`) is looked up in `pg_type` when its first result arrives; sqlx looks it up while preparing. If that lookup fails or is cancelled, the caller gets an error for a statement that has already run, where sqlx fails before running it. No stage 3 caller reaches this; stage 4 resolves it before execution if a ported writer returns such a column on a fresh connection under a deadline.
- **Errors** keep the server's SQLSTATE, message, detail, constraint and table. Upstream branches on SQLSTATE (unique violations, foreign keys) and on constraint names. A failure while connecting is the exception: libpq reports it only as text, which the port parses, so a server whose `lc_messages` is not English yields a protocol error with that text where sqlx yields a database error with its fields.
- **Cancellation:** a query whose coroutine is cancelled sends a cancel request. The connection is then discarded, not returned to the pool.

## The pool

Upstream's `pool::build`, with sqlx 0.8.6's defaults for everything it does not set:

| Setting | Value |
|---|---|
| Maximum connections | 20 |
| Minimum connections | 0 |
| Acquire timeout | 5 s, after which the acquire fails with sqlx's pool-timeout error |
| Test before acquire | off |
| Ping before acquire | only for a connection idle for 60 s or more. A failed ping discards it and the acquire tries another |
| Idle timeout | 10 min |
| Maximum lifetime | 30 min |
| Fairness | first come, first served |

The pool is shared by every worker thread. Acquire and release are safe from any thread, and a connection is used by one coroutine at a time.

## Migrations

### Files

- **Location.** The migrations are carried under `carried/crates/eros-engine-store/migrations/`, byte for byte, and checked against the pin like every carried file.
- **Embedding.** The build embeds them into the executable.
- **Naming.**
  - **Version:** the leading digits of the file name.
  - **Description:** the rest of the name, without `.sql` and with `_` turned into spaces.
  - **`no_tx`:** set when the file starts with `-- no-transaction`.
  - **Checksum:** SHA-384 of the file's bytes.

  All four exactly as `sqlx::migrate!` derives them.

### The run

`migrate` reproduces `eros_engine_store::migrate` and sqlx's `Migrator::run`, step for step and with the same SQL:

1. **Collapse.** One transaction, under `pg_advisory_xact_lock(72310000)`:
   - check for the bookkeeping table;
   - refuse a history older than v2.3.1, or one with a failed row in the folded range;
   - otherwise fold rows 0–77 into one version-0 row carrying the baseline's checksum.
2. **Lock.** `pg_advisory_lock`, with sqlx's lock id: `0x3d32ad9e × CRC-32/ISO-HDLC(current_database())`.
3. **Prepare.** Create `_sqlx_migrations` with sqlx's DDL, refuse a dirty version, then check the applied rows:
   - every applied version must exist as a file;
   - every applied checksum must match its file.
4. **Apply.** Each pending migration runs in its own transaction, together with its bookkeeping insert (`execution_time = -1`). Then the update of `execution_time`, in nanoseconds. A `no_tx` migration runs without the transaction.
5. **Unlock.**

### Errors

An error leaves the process with status 1, the same message text upstream prints, and the same exit code. That covers:
- the collapse's two refusals;
- sqlx's checks: dirty, version missing, version mismatch;
- a failing migration;
- a connection failure.

Upstream prints these as an `anyhow` error chain (`Error: migrate failed` followed by `Caused by:` lines). The C++ build prints the same chain.

### Subcommand

`eros-engine-cpp migrate` reads `DATABASE_URL`, builds the pool, runs the steps above and exits 0. A missing `DATABASE_URL` fails as upstream does.

Upstream loads a `.env` file (`dotenvy::dotenv()`) before it reads the environment. This stage reads the process environment only; `.env` loading is ported in stage 4 together with the server's configuration, and covers every subcommand from then on.

## Tests

- **Unit tests.** C++ unit tests run against a real Postgres with pgvector, given by `DATABASE_URL`, each in its own fresh database. They cover:
  - URL and environment parsing, against sqlx's own parse cases;
  - the startup parameters, read back with `SHOW`;
  - parameter and result types, round-tripped;
  - SQLSTATE and constraint fields in errors;
  - cancellation;
  - the pool's ping, discard, timeout and lifetimes, including upstream's two pool tests: a hot connection is not pinged, a stale one is replaced;
  - every test in upstream's `migrate.rs`, re-expressed: collapse from v2.3.1, a fresh database, refusal of history before v2.3.1, refusal of a dirty folded row, a second run that changes nothing, the baseline's own guard, and an index for every foreign key.
- **Interop job** (Linux CI). Postgres 17 with pgvector as a service container, and upstream's published image (`ghcr.io/etherfunlab/eros-engine:<tag without v>`, read from `UPSTREAM`), which runs `migrate`. Nothing is built locally. Four checks:
  - The C++ build migrates a fresh database. Upstream's `migrate` then succeeds and changes nothing. The reverse holds as well.
  - Two fresh databases, one migrated by each server, have identical `pg_dump --schema-only` output. Their `_sqlx_migrations` rows are identical apart from `installed_on` and `execution_time`.
  - A fabricated v2.3.1 history collapses identically under each server.
  - A database that one server leaves dirty is refused by the other with the same message.
- **Local runs.** Use a local Postgres 17 or later with `pgvector`. Homebrew's `pgvector` bottle is built for `postgresql@18` and later, which is what CI's macOS leg uses. Where `DATABASE_URL` is unset, the database tests are skipped with a message. CI always sets it.

## Left to the builder

- The C++ interface of the query layer: how statements, parameters and rows are written in C++, and whether row types are declared per query or read by position. It must suit porting 48,000 lines of sqlx calls one by one in stages 4 and 5.
- The result format: text or binary, per type.
- How the migrations are embedded: a generated source file or an assembler include.
- Where in the CI workflow the interop job sits.
