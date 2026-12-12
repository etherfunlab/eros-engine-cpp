#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Tests tools/check-carried.sh against a local fixture standing in for eros-engine.
set -euo pipefail

script="$(cd "$(dirname "$0")/.." && pwd)/check-carried.sh"
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT

g() { git -c user.name=test -c user.email=test@example.invalid -c init.defaultBranch=main "$@"; }

# The fixture upstream: one file, tagged v9.9.9.
fixture="$scratch/upstream-repo"
mkdir -p "$fixture/crates"
printf 'select 1;\n' > "$fixture/crates/a.sql"
g -C "$fixture" init -q
g -C "$fixture" add -A
g -C "$fixture" commit -q -m fixture
g -C "$fixture" tag v9.9.9

failures=0
n=0

# new_target <upstream-line>: a fresh target repository with UPSTREAM written as given.
new_target() {
  n=$((n + 1))
  target="$scratch/target-$n"
  mkdir -p "$target"
  g -C "$target" init -q
  printf '%b' "$1" > "$target/UPSTREAM"
}

# carry <path> <content>: put a carried file under carried/ in the current target.
carry() {
  mkdir -p "$target/carried/$(dirname "$1")"
  printf '%b' "$2" > "$target/carried/$1"
}

# check <name> <repo> <expected status> <expected line>
check() {
  g -C "$target" add -A
  local out status=0
  out=$(cd "$target" && EROS_UPSTREAM_REPO="$2" "$script" 2>&1) || status=$?
  if [ "$status" -eq "$3" ] && printf '%s\n' "$out" | grep -qxF "$4"; then
    echo "ok: $1"
  else
    echo "FAIL: $1 (status $status, want $3; output:)"
    printf '%s\n' "$out" | sed 's/^/    /'
    failures=$((failures + 1))
  fi
}

new_target 'v9.9.9\n'
check "empty set passes offline" /nonexistent 0 "no carried files"

new_target 'v9.9.9\n'
carry crates/a.sql 'select 1;\n'
check "identical passes" "$fixture" 0 "carried files match v9.9.9"

new_target 'v9.9.9\r\n'
carry crates/a.sql 'select 1;\n'
check "CRLF in UPSTREAM is stripped" "$fixture" 0 "carried files match v9.9.9"

new_target 'v9.9.9\n'
carry crates/a.sql 'select 2;\n'
check "one byte differs" "$fixture" 1 "differs: crates/a.sql"

new_target 'v9.9.9\n'
carry crates/b.sql 'select 1;\n'
check "file absent upstream" "$fixture" 1 "missing upstream: crates/b.sql"

new_target 'v9.9.10\n'
carry crates/a.sql 'select 1;\n'
check "tag not published" "$fixture" 1 "upstream tag v9.9.10 not found in $fixture"

if [ "$failures" -ne 0 ]; then
  echo "$failures case(s) failed"
  exit 1
fi
echo "all cases passed"
