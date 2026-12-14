// SPDX-License-Identifier: MIT
// `openrouter.*` ops over provider error bodies: `parse_error_body`,
// `ParsedErrorBody::message_only`, `retry_after_secs` and `constants`. The shapes are described in
// `tools/llm-golden/src/ops/openrouter_errors.rs`.

#include "eros/llm/http_types.hpp"
#include "eros/llm/openrouter_types.hpp"

#include "support/golden_runner.hpp"
#include "support/llm_error_recipe.hpp"
#include "support/openrouter_case.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

namespace eros::llm::testing {

namespace {

using core::Value;

OpTable openrouter_errors_ops() {
  OpTable ops;
  ops["openrouter.parse_error_body"] = [](const Value& input, CaseContext&) {
    return ok(
        parsed_body_golden(openrouter::parse_error_body(input.get_ref<const std::string&>())));
  };
  ops["openrouter.ParsedErrorBody::message_only"] = [](const Value& input, CaseContext&) {
    return ok(parsed_body_golden(
        openrouter::ParsedErrorBody::message_only(input.get_ref<const std::string&>())));
  };
  // `[[name, value], ...]`, each appended in order.
  ops["openrouter.retry_after_secs"] = [](const Value& input, CaseContext&) {
    http::HeaderMap headers;
    for (const Value& pair : input) {
      headers.append(pair.at(0).get<std::string>(), pair.at(1).get<std::string>());
    }
    const auto seconds = openrouter::retry_after_secs(headers);
    return ok(seconds ? Value(*seconds) : Value(nullptr));
  };
  ops["openrouter.constants"] = [](const Value&, CaseContext&) {
    return ok(Value::object({
        {"STREAM_IDLE_TIMEOUT_MSG", std::string{openrouter::STREAM_IDLE_TIMEOUT_MSG}},
        {"VISION_TASK", vision_task()},
    }));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::openrouter_errors") { run_area("openrouter_errors", openrouter_errors_ops()); }

} // namespace eros::llm::testing
