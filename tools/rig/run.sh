#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Runs the same scenarios against this port's server and upstream's, and compares what they
# answered, sent to the model provider and wrote to their databases. README.md says more.
#
#   tools/rig/run.sh <cpp-binary> <image>
#   tools/rig/run.sh <cpp-binary> --cpp-only
#
# <image> is upstream's published image. With --cpp-only the C++ binary runs twice and is compared
# with itself: that tests the rig and the C++ half without Docker, not the interop.
#
# Environment:
#   DATABASE_URL  A postgres:// or postgresql:// URL of a database on a Postgres server with
#                 pgvector on which the user can create databases. Each half creates a database
#                 rig_<8 hex digits> beside it and drops it when it ends; nothing else is touched.
#   PSQL          The psql command line, default `psql`.
#   RIG_OUT       Where the results go; must not exist yet. Default: a new temporary directory,
#                 kept only when the run fails.
set -euo pipefail

usage() {
  echo "usage: $0 <cpp-binary> (<image> | --cpp-only)" >&2
  exit 2
}

[ $# -eq 2 ] || usage
cpp=$1
case $2 in
--cpp-only) other=cpp-again ;;
'' | -*) usage ;;
*) other=upstream ;;
esac
: "${DATABASE_URL:?DATABASE_URL is required}"
[ -x "$cpp" ] || {
  echo "not an executable: $cpp" >&2
  exit 2
}
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)

if [ -n "${RIG_OUT:-}" ]; then
  results=$RIG_OUT
  [ ! -e "$results" ] || {
    echo "RIG_OUT exists already: $results" >&2
    exit 2
  }
  mkdir -p "$results"
  kept=1
else
  results=$(mktemp -d)
  kept=''
fi

status=0
python3 "$here/driver.py" "$results" "$cpp" "$2" || status=$?
if [ "$status" -eq 0 ]; then
  python3 "$here/compare.py" "$results/cpp" "$results/$other" || status=$?
fi

if [ "$status" -ne 0 ]; then
  echo "results: $results" >&2
elif [ -z "$kept" ]; then
  rm -rf "$results"
fi
if [ "$2" = --cpp-only ]; then
  echo "(the C++ server compared with itself, not an interop result)"
fi
exit "$status"
