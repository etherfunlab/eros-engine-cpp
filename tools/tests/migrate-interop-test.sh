#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Tests the database handling of tools/migrate-interop.sh with a fake psql, pg_dump and C++ binary,
# which record what they are asked and touch no server.
set -euo pipefail

script=${SCRIPT:-"$(cd "$(dirname "$0")/.." && pwd)/migrate-interop.sh"}
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT

log=$scratch/psql.log
cat >"$scratch/psql" <<FAKE
#!/usr/bin/env bash
printf '%s\n' "\$*" >>"$log"
FAKE
cat >"$scratch/pg_dump" <<FAKE
#!/usr/bin/env bash
printf 'pg_dump %s\n' "\$*" >>"$log"
FAKE
# A migrate that fails, so that the run stops at its first check.
cat >"$scratch/cpp" <<'FAKE'
#!/usr/bin/env bash
exit 3
FAKE
chmod +x "$scratch/psql" "$scratch/pg_dump" "$scratch/cpp"

failures=0

# run <url>: the script on <url>, its exit status in $status and its stderr in $err.
run() {
  : >"$log"
  status=0
  err=$(DATABASE_URL=$1 PSQL=$scratch/psql PG_DUMP=$scratch/pg_dump \
    bash "$script" "$scratch/cpp" --cpp-only 2>&1 >/dev/null) || status=$?
}

failed() {
  echo "FAIL: $*" >&2
  failures=$((failures + 1))
}

# A URL the script cannot point at its own databases is refused before anything runs.
for url in \
  'postgres://u@localhost/postgres?dbname=shared' \
  'postgres://u@localhost/postgres?sslmode=disable&dbname=shared' \
  'postgres://u@localhost/postgres?service=shared' \
  'postgres://u@localhost/postgres?db%6Eame=shared' \
  'postgres://u@localhost/postgres#x' \
  'host=localhost dbname=shared' \
  $'postgres://u@localhost/postgres?application_name=x\n&dbname=shared' \
  $'postgres://u@localhost/postgres?application_name=x\r&dbname=shared' \
  $'postgres://u@localhost/postgres\n'; do
  run "$url"
  [ "$status" -eq 2 ] || failed "$url: exit $status, not 2"
  [[ $err == *refused* ]] || failed "$url: no refusal on stderr: $err"
  [ ! -s "$log" ] || failed "$url: psql or pg_dump ran: $(cat "$log")"
done

# The run creates six databases of its own, then drops those and no other.
run 'postgres://u@localhost:5432/postgres?sslmode=disable'
[ "$status" -eq 1 ] || failed "the run exited $status, not 1: $err"
created=$(sed -nE 's/.*CREATE DATABASE ([^ ]+).*/\1/p' "$log" | sort)
dropped=$(sed -nE 's/.*DROP DATABASE IF EXISTS ([^ ]+).*/\1/p' "$log" | sort)
[ "$(wc -l <<<"$created")" -eq 6 ] || failed "created: $created"
grep -qvE '^eros_interop_[0-9a-f]{8}_[a-f]$' <<<"$created" && failed "a name outside the run's own: $created"
[ "$created" = "$dropped" ] || failed "dropped $dropped, created $created"
grep -q 'postgres://u@localhost:5432/postgres?sslmode=disable' "$log" ||
  failed "the server's own database was not where the databases were made: $(cat "$log")"

if [ "$failures" -ne 0 ]; then
  echo "$failures failure(s)" >&2
  exit 1
fi
echo "all migrate-interop tests passed"
