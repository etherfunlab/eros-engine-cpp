#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Proves that this port's `migrate` and upstream's are interchangeable on one database.
#
#   tools/migrate-interop.sh <cpp-binary> <image>
#   tools/migrate-interop.sh <cpp-binary> --cpp-only
#
# <image> is upstream's published image, run as `docker run … <image> migrate`; its entrypoint is
# the engine binary. With --cpp-only the upstream's side of every check runs the C++ binary as
# well: that tests the script and the C++ half without Docker, not the interop.
#
# Environment:
#   DATABASE_URL  A postgres:// or postgresql:// URL of a database on a Postgres server on which
#                 the user can create databases. The script creates six databases beside it,
#                 eros_interop_<8 random hex digits>_a to _f, and drops them when it ends; it
#                 touches no other database. A URL whose query names a database (`dbname=`) or a
#                 service file entry (`service=`), or that has a fragment, is refused: the script
#                 could not point it at its own databases. Never printed.
#   PSQL          The psql command line, default `psql`.
#   PG_DUMP       The pg_dump command line, default `pg_dump`. pg_dump refuses a server newer than
#                 itself and its output varies with its version, so where the host's clients are
#                 older than the server, run them from the server's image, with `-i` for psql:
#                 PSQL='docker run --rm -i --network host pgvector/pgvector:pg17 psql'
set -euo pipefail
set -o errtrace

usage() {
  echo "usage: $0 <cpp-binary> (<image> | --cpp-only)" >&2
  exit 2
}

[ $# -eq 2 ] || usage
cpp=$1
case $2 in
--cpp-only) image='' ;;
'' | -*) usage ;;
*) image=$2 ;;
esac
: "${DATABASE_URL:?DATABASE_URL is required}"
# A line break would hide the rest of the URL from the checks below, which read one line, while
# url_of and the clients still use it.
if [[ $DATABASE_URL == *$'\n'* || $DATABASE_URL == *$'\r'* ]]; then
  echo "DATABASE_URL holds a line break; refused" >&2
  exit 2
fi
[ -x "$cpp" ] || {
  echo "not an executable: $cpp" >&2
  exit 2
}

read -r -a psql_cmd <<<"${PSQL:-psql}"
read -r -a dump_cmd <<<"${PG_DUMP:-pg_dump}"
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
baseline=$root/carried/crates/eros-engine-store/migrations/0000_baseline.sql
# The forms url_of rewrites safely: a URL whose query cannot name another database. libpq
# percent-decodes a parameter's name, so a name holding `%` is refused as well.
refuse_url() {
  echo "DATABASE_URL $1; refused" >&2
  exit 2
}
case $DATABASE_URL in
postgres://* | postgresql://*) ;;
*) refuse_url "is not a postgres:// or postgresql:// URL" ;;
esac
[[ $DATABASE_URL != *'#'* ]] || refuse_url "has a fragment"
if [[ $DATABASE_URL == *'?'* ]]; then
  IFS='&' read -r -a parameters <<<"${DATABASE_URL#*\?}"
  for parameter in ${parameters[@]+"${parameters[@]}"}; do
    case ${parameter%%=*} in
    dbname | service | *%*) refuse_url "names a database or a service in its query" ;;
    esac
  done
fi

# The databases of this run: a fixed prefix and a random suffix, so that no other database's name
# can match.
run_id=$(od -An -N4 -tx1 /dev/urandom | tr -d ' \n')
prefix=eros_interop_${run_id}
work=$(mktemp -d)
created=()
cleanup() {
  local db
  for db in ${created[@]+"${created[@]}"}; do
    psql_at "$DATABASE_URL" -c "DROP DATABASE IF EXISTS $db WITH (FORCE)" >/dev/null 2>&1 || true
  done
  rm -rf "$work"
}
trap cleanup EXIT

current=setup
trap 'echo "FAIL check $current: a command failed at line $LINENO" >&2' ERR

fail() {
  echo "FAIL check $current: $*" >&2
  exit 1
}

begin() {
  current=$1
  echo "check $1"
}

# DATABASE_URL with its database replaced by this run's database $1 (a to f).
url_of() {
  sed -E "s#^([a-z]+://[^/?]*)(/[^?]*)?(\\?.*)?\$#\\1/${prefix}_$1\\3#" <<<"$DATABASE_URL"
}

# psql on the URL $1, quiet, unaligned and tuples only, stopping at the first error and showing
# warnings and worse; stdin and the arguments after the URL are psql's.
psql_at() {
  local url=$1
  shift
  "${psql_cmd[@]}" "$url" -X -q -A -t -v ON_ERROR_STOP=1 -c 'SET client_min_messages = warning' "$@"
}

psql_db() {
  local db=$1
  shift
  psql_at "$(url_of "$db")" "$@"
}

# Runs the SQL on stdin against database $1 in one transaction.
psql_script() {
  psql_db "$1" --single-transaction -f - >/dev/null
}

# A database that lived through v2.3.1: the bookkeeping table sqlx 0.8 would have made, the schema
# (the baseline body is exactly that) and bookkeeping rows 0 to 77, row 0 standing in for the old
# 0000_schema.sql, whose checksum differs from the baseline's. The same SQL as
# store/tests/migrate_test.cpp, which in turn follows upstream's migrate.rs test.
fabricate_v2_3_1() {
  psql_script "$1" <<'SQL'
CREATE TABLE public._sqlx_migrations (version BIGINT PRIMARY KEY, description TEXT NOT NULL, installed_on TIMESTAMPTZ NOT NULL DEFAULT now(), success BOOLEAN NOT NULL, checksum BYTEA NOT NULL, execution_time BIGINT NOT NULL);
SQL
  psql_script "$1" <"$baseline"
  psql_script "$1" <<'SQL'
INSERT INTO _sqlx_migrations (version, description, success, checksum, execution_time) SELECT v, 'legacy', true, '\xdead'::bytea, 0 FROM generate_series(0, 77) v;
SQL
}

runs=0
out=''
err=''

# Runs the migrate subcommand of $1 (cpp or upstream) on database $2, its stdout and stderr in the
# files named by $out and $err; returns its exit status. The URL goes to upstream's container by
# name, so it is not on a command line.
run_migrate() {
  local impl=$1 db=$2 status=0
  runs=$((runs + 1))
  out=$work/run$runs.out
  err=$work/run$runs.err
  if [ "$impl" = upstream ] && [ -n "$image" ]; then
    DATABASE_URL=$(url_of "$db") docker run --rm --network host -e DATABASE_URL "$image" migrate \
      >"$out" 2>"$err" || status=$?
  else
    DATABASE_URL=$(url_of "$db") "$cpp" migrate >"$out" 2>"$err" || status=$?
  fi
  return "$status"
}

show_logs() {
  echo "--- $1 on database $2, stdout" >&2
  cat "$out" >&2
  echo "--- $1 on database $2, stderr" >&2
  cat "$err" >&2
}

# Migrates database $2 with $1; the check fails unless that exits 0.
migrate() {
  local status=0
  run_migrate "$1" "$2" || status=$?
  if [ "$status" -ne 0 ]; then
    show_logs "$1" "$2"
    fail "$1's migrate on database $2 exited $status"
  fi
}

# Migrates database $2 with $1; the check fails unless that exits 1, as a refusal does.
refuse() {
  local status=0
  run_migrate "$1" "$2" || status=$?
  if [ "$status" -ne 1 ]; then
    show_logs "$1" "$2"
    fail "$1's migrate on database $2 exited $status, not 1"
  fi
}

# Writes the bookkeeping rows of database $1 to the file $2, without the two columns that vary
# from run to run.
rows() {
  psql_db "$1" -c "SELECT version, description, success, encode(checksum, 'hex') FROM _sqlx_migrations ORDER BY version" >"$2" ||
    fail "cannot read the bookkeeping rows of database $1"
  [ -s "$2" ] || fail "database $1 has no bookkeeping rows"
}

# Writes the schema of database $1 to the file $2. pg_dump's plain format opens and closes with
# `\restrict <key>` and `\unrestrict <key>`, a key it draws at random for every dump.
schema() {
  { "${dump_cmd[@]}" "$(url_of "$1")" --schema-only --no-owner | sed -E '/^\\(un)?restrict /d' >"$2"; } ||
    fail "cannot dump the schema of database $1"
  [ -s "$2" ] || fail "the schema of database $1 is empty"
}

# Writes the rows of every table of database $1 but the bookkeeping table to the file $2. A seeded
# row's `now()` differs between two runs, so every timestamp with a time zone reads as one. pg_dump
# warns about the circular foreign keys of a data-only dump; its stderr is shown only if it fails.
data() {
  { "${dump_cmd[@]}" "$(url_of "$1")" --data-only --no-owner \
    --exclude-table=public._sqlx_migrations 2>"$work/pg_dump.err" |
    sed -E -e '/^\\(un)?restrict /d' \
      -e 's/[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}:[0-9]{2}(\.[0-9]+)?[+-][0-9]{2}(:[0-9]{2})?/<timestamptz>/g' \
      >"$2"; } || {
    cat "$work/pg_dump.err" >&2
    fail "cannot dump the data of database $1"
  }
  [ -s "$2" ] || fail "the data dump of database $1 is empty"
}

# Fails the check unless the files $1 and $2 are identical; $3 says what they hold.
same() {
  if ! cmp -s "$1" "$2"; then
    { diff -u "$1" "$2" || true; } | head -n 80 >&2
    fail "$3 differ"
  fi
}

for db in a b c d e f; do
  psql_at "$DATABASE_URL" -c "CREATE DATABASE ${prefix}_$db"
  created+=("${prefix}_$db")
done

if [ -z "$image" ]; then
  echo "--cpp-only: the upstream side of each check runs the C++ binary"
fi

begin "1, C++ then upstream"
migrate cpp a
rows a "$work/1-first"
migrate upstream a
rows a "$work/1-second"
same "$work/1-first" "$work/1-second" "the bookkeeping rows before and after the second run"

begin "2, upstream then C++"
migrate upstream b
rows b "$work/2-first"
migrate cpp b
rows b "$work/2-second"
same "$work/2-first" "$work/2-second" "the bookkeeping rows before and after the second run"

begin "3, identical results"
migrate cpp c
migrate upstream d
rows c "$work/3-cpp-rows"
rows d "$work/3-upstream-rows"
same "$work/3-cpp-rows" "$work/3-upstream-rows" "the bookkeeping rows of C++ and upstream"
schema c "$work/3-cpp-schema"
schema d "$work/3-upstream-schema"
same "$work/3-cpp-schema" "$work/3-upstream-schema" "the schemas of C++ and upstream"
data c "$work/3-cpp-data"
data d "$work/3-upstream-data"
same "$work/3-cpp-data" "$work/3-upstream-data" "the rows of C++ and upstream"

begin "4, collapsing a v2.3.1 history"
fabricate_v2_3_1 e
fabricate_v2_3_1 f
migrate cpp e
migrate upstream f
rows e "$work/4-cpp-rows"
rows f "$work/4-upstream-rows"
same "$work/4-cpp-rows" "$work/4-upstream-rows" "the bookkeeping rows of C++ and upstream"
schema e "$work/4-cpp-schema"
schema f "$work/4-upstream-schema"
same "$work/4-cpp-schema" "$work/4-upstream-schema" "the schemas of C++ and upstream"

begin "5, refusing a failed migration"
psql_db a -c "UPDATE _sqlx_migrations SET success = false WHERE version = 90"
refuse cpp a
cpp_err=$err
refuse upstream a
upstream_err=$err
grep -q 'migration 90 is partially applied' "$cpp_err" ||
  fail "the C++ refusal does not name migration 90 as partially applied"
if ! cmp -s "$cpp_err" "$upstream_err"; then
  echo "--- C++ stderr" >&2
  cat -vet "$cpp_err" >&2
  echo "--- upstream stderr" >&2
  cat -vet "$upstream_err" >&2
  fail "the two refusals differ on stderr"
fi

if [ -z "$image" ]; then
  echo "all checks passed (C++ only, not an interop result)"
else
  echo "all checks passed"
fi
