// SPDX-License-Identifier: MIT
// `error.LlmError`: an `LlmError` built from a recipe, answered as the error outcome its variant
// name and Display text make. The recipes are described in `tools/llm-golden/src/ops/error.rs`.

#include "support/golden_runner.hpp"
#include "support/llm_error_recipe.hpp"

#include <catch2/catch_test_macros.hpp>

namespace eros::llm::testing {

namespace {

OpTable error_ops() {
  OpTable ops;
  ops["error.LlmError"] = [](const core::Value& input, CaseContext&) {
    return llm_error_outcome(llm_error_from_recipe(input));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::error") { run_area("error", error_ops()); }

} // namespace eros::llm::testing
