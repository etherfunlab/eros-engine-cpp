#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Fails when nlohmann's own JSON text functions appear in C++ outside the tests: every JSON text a
# client, a provider or the database can observe goes through the core reader and writer
# (`eros/core/json_read.hpp`, `eros/core/json_write.hpp`). It looks for `.dump(` or `->dump(`,
# `nlohmann::to_string(`, the `_json` literal, and `parse(` called on a JSON type (`Json::parse(`,
# `Value::parse(`, `json::parse(`, `ordered_json::parse(`); a `parse` of anything else, such as
# `Uuid::parse(`, is not JSON text. Streaming a JSON value with `<<` is not looked for: no pattern
# tells it apart from streaming anything else.
set -euo pipefail

cd "$(git rev-parse --show-toplevel)"

pattern='(\.|->)dump\(|(^|[^A-Za-z0-9_])(Json|Value|json|ordered_json)::parse\('
pattern+='|nlohmann::to_string\(|"_json([^A-Za-z0-9_]|$)'
status=0
hits=$(git grep -n -E "$pattern" -- '*.cpp' '*.hpp' '*.inc' ':!:*/tests/*') || status=$?
case $status in
0)
  echo "nlohmann's JSON text functions outside the tests; use the core reader and writer:"
  echo "$hits"
  exit 1
  ;;
1) echo "no nlohmann JSON text outside the tests" ;;
*)
  echo "git grep failed with status $status" >&2
  exit "$status"
  ;;
esac
