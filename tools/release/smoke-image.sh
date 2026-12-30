#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Checks a built image before it is released: its version and licences, a database migrated and
# served, and that the executable trusts public certificates through the image's CA bundle.
#
#   tools/release/smoke-image.sh <image> [<version>]
#
# <version> is what the image must report, by default the version in UPSTREAM. Needs Docker, curl,
# jq and the network; starts a Postgres of its own and removes it.
set -euo pipefail

[ $# -ge 1 ] && [ $# -le 2 ] || {
  echo "usage: $0 <image> [<version>]" >&2
  exit 2
}
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
upstream=$(tr -d '[:space:]' <"$root/UPSTREAM")
image=$1
version=${2:-${upstream#v}}
testdata=$root/tools/fake-provider/testdata
bundle=/etc/ssl/certs/ca-certificates.crt

work=$(mktemp -d)
db=eros-smoke-db-$$
server=eros-smoke-server-$$
cleanup() {
  docker rm -f "$server" "$db" >/dev/null 2>&1 || true
  rm -rf "$work"
}
trap cleanup EXIT

fail() {
  echo "FAIL: $*" >&2
  [ ! -s "$work/out" ] || cat "$work/out" >&2
  exit 1
}

# Waits up to a minute for a command to succeed.
wait_for() {
  for _ in $(seq 60); do
    "$@" >/dev/null 2>&1 && return
    sleep 1
  done
  return 1
}

# Runs the image in the database's network, where Postgres is localhost, with the variables a boot
# needs; the arguments are docker's options, the image and its command.
run() {
  docker run --network "container:$db" -e OPENROUTER_API_KEY=smoke -e VOYAGE_API_KEY=smoke \
    -e DATABASE_URL="postgres://postgres:smoke@localhost:5432/postgres" "$@"
}

echo "version"
docker run --rm "$image" --version >"$work/out"
[ "$(cat "$work/out")" = "eros-engine-cpp $version (eros-engine $upstream)" ] ||
  fail "--version does not report $version"
docker run --rm "$image" print-openapi >"$work/openapi.json"
[ "$(jq -r .info.version "$work/openapi.json")" = "$version" ] ||
  fail "print-openapi does not report $version"

echo "licences"
docker run --rm --entrypoint sh "$image" -c '
  cd /usr/share/doc/eros-engine-cpp && test -s LICENSE && test -s NOTICE &&
  test -s LICENSES/Apache-2.0.txt && test -s LICENSES/dependencies/openssl.txt' ||
  fail "a licence file is missing"

# Postgres with a certificate for localhost that only the test CA vouches for.
cat >"$work/tls.sh" <<'TLS'
install -m 600 /testdata/server-key.pem "$PGDATA/server.key"
install -m 600 /testdata/server.pem "$PGDATA/server.crt"
echo "ssl = on" >>"$PGDATA/postgresql.conf"
TLS
chmod 755 "$work"
chmod 644 "$work/tls.sh"
docker run -d --name "$db" -p 127.0.0.1::8080 -e POSTGRES_PASSWORD=smoke \
  -v "$work/tls.sh:/docker-entrypoint-initdb.d/tls.sh:ro" -v "$testdata:/testdata:ro" \
  pgvector/pgvector:pg17 >/dev/null
# The server that runs the init scripts listens on its socket only.
wait_for docker exec "$db" pg_isready -q -h localhost -U postgres || fail "Postgres did not start"

echo "migrate, seed-personas and serve"
run --rm "$image" migrate >"$work/out" 2>&1 || fail "migrate"
run --rm "$image" seed-personas >"$work/out" 2>&1 || fail "seed-personas"
run -d --name "$server" -e SUPABASE_JWT_SECRET=smoke "$image" >/dev/null
url=http://$(docker port "$db" 8080/tcp)/healthz
wait_for curl -fsS "$url" || {
  docker logs "$server" >"$work/out" 2>&1
  fail "serve does not answer $url"
}
curl -fsS "$url" >"$work/out"
[ "$(jq -r '.status + " " + .version' "$work/out")" = "ok $version" ] ||
  fail "/healthz does not report $version"
docker logs "$server" >"$work/out" 2>&1
grep -qF " version=$version " "$work/out" || fail "the start-up line does not report $version"

# At boot the server fetches its JWKS. This URL answers 401 to a client that has accepted its
# certificate, and boot is refused naming whichever failed.
echo "HTTPS with the image's CA bundle, and without"
jwks=https://ghcr.io/v2/
run --rm -e SUPABASE_JWKS_URL=$jwks "$image" >"$work/out" 2>&1 && fail "$jwks served a JWKS"
grep -qF "fetch jwks $jwks: HTTP status client error (401" "$work/out" ||
  fail "$jwks did not answer 401"
run --rm -e SUPABASE_JWKS_URL=$jwks --tmpfs /etc/ssl/certs "$image" >"$work/out" 2>&1 &&
  fail "$jwks served a JWKS"
grep -qF "fetch jwks $jwks: error sending request" "$work/out" ||
  fail "$jwks was reached without a CA bundle"

# libpq reads the same bundle under `sslmode=verify-full`.
echo "verify-full with the server's CA in the image's bundle, and without"
verified="postgres://postgres:smoke@localhost:5432/postgres?sslmode=verify-full"
run --rm -e DATABASE_URL="$verified" -v "$testdata/ca.pem:$bundle:ro" "$image" migrate \
  >"$work/out" 2>&1 || fail "the bundle does not reach libpq"
run --rm -e DATABASE_URL="$verified" "$image" migrate >"$work/out" 2>&1 &&
  fail "an unknown CA was trusted"
grep -qF "certificate verify failed" "$work/out" || fail "libpq did not verify the certificate"

echo "all checks passed"
