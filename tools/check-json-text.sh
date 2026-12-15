#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Fails when nlohmann's own JSON text functions appear in C++ outside the tests: every JSON text a
# client, a provider or the database can observe goes through the core reader and writer
# (`eros/core/json_read.hpp`, `eros/core/json_write.hpp`). It looks for `.dump(` or `->dump(`, and
# for `parse(` called on a JSON type (`Json::parse(`, `Value::parse(`, `json::parse(`,
# `ordered_json::parse(`); a `parse` of anything else, such as `Uuid::parse(`, is not JSON text.
set -euo pipefail

cd "$(git rev-parse --show-toplevel)"

pattern='(\.|->)dump\(|(^|[^A-Za-z0-9_])(Json|Value|json|ordered_json)::parse\('
if hits=$(git ls-files -z -- '*.cpp' '*.hpp' '*.inc' ':!:*/tests/*' |
  xargs -0 grep -n -E "$pattern"); then
  echo "nlohmann's JSON text functions outside the tests; use the core reader and writer:"
  echo "$hits"
  exit 1
fi
echo "no nlohmann JSON text outside the tests"
