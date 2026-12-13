// SPDX-License-Identifier: MIT
// `openrouter.clean_response`: the reply cleaner of the OpenRouter module.

#include "eros/llm/openrouter_types.hpp"

#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

namespace eros::llm::testing {

namespace {

OpTable openrouter_text_ops() {
  OpTable ops;
  ops["openrouter.clean_response"] = [](const core::Value& input, CaseContext&) {
    return ok(openrouter::clean_response(input.get_ref<const std::string&>()));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::openrouter_text") { run_area("openrouter_text", openrouter_text_ops()); }

} // namespace eros::llm::testing
