#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Compares every tracked file under carried/ with the same path in eros-engine at the tag in
# UPSTREAM. The upstream repository can be overridden with EROS_UPSTREAM_REPO.
set -euo pipefail

cd "$(git rev-parse --show-toplevel)"
tag=$(head -n 1 UPSTREAM | tr -d '[:space:]')
repo=${EROS_UPSTREAM_REPO:-https://github.com/etherfunlab/eros-engine.git}

files=$(git ls-files carried/)
if [ -z "$files" ]; then
  echo "no carried files"
  exit 0
fi

if ! refs=$(git ls-remote --tags "$repo" "refs/tags/$tag" 2>/dev/null); then
  echo "cannot reach $repo"
  exit 1
fi
if [ -z "$refs" ]; then
  echo "upstream tag $tag not found in $repo"
  exit 1
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
git -c advice.detachedHead=false clone -q --depth 1 --branch "$tag" "$repo" "$work/up" 2>/dev/null

status=0
while IFS= read -r path; do
  rel=${path#carried/}
  if [ ! -f "$work/up/$rel" ]; then
    echo "missing upstream: $rel"
    status=1
  elif ! cmp -s "$path" "$work/up/$rel"; then
    echo "differs: $rel"
    status=1
  fi
done <<< "$files"

if [ "$status" -eq 0 ]; then
  echo "carried files match $tag"
fi
exit "$status"
