// SPDX-License-Identifier: MIT
// `failure.*`: the failure records and their status functions. The shapes are described in
// `tools/llm-golden/src/ops/failure.rs`.

#include "eros/llm/failure.hpp"

#include "support/golden_runner.hpp"
#include "support/llm_error_recipe.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <variant>

namespace eros::llm::testing {

namespace {

using core::Json;
using core::Value;

// What serde writes for `value`.
template <class T> Value written(const T& value) {
  const Json json = value;
  return json;
}

// A value read as serde reads a `T`, written back as serde writes it; a refusal is the error kind
// `Serde`, whose wording is free.
template <class T> OpResult round_trip(const Value& input) {
  try {
    return ok(written(Json(input).get<T>()));
  } catch (const Json::exception&) {
    return error("Serde");
  }
}

failure::AttemptFailure attempt_failure(const Value& input) {
  return Json(input).get<failure::AttemptFailure>();
}

OpTable failure_ops() {
  OpTable ops;
  ops["failure.is_upstream_status"] = [](const Value& input, CaseContext&) {
    return ok(failure::is_upstream_status(input.get<std::uint16_t>()));
  };
  ops["failure.is_retryable_status"] = [](const Value& input, CaseContext&) {
    return ok(failure::is_retryable_status(input.get<std::uint16_t>()));
  };
  ops["failure.response_status_for"] = [](const Value& input, CaseContext&) {
    return ok(failure::response_status_for(attempt_failure(input)));
  };
  ops["failure.AttemptFailure"] = [](const Value& input, CaseContext&) {
    try {
      const auto read = attempt_failure(input);
      return ok(Value::object({
          {"failure", written(read)},
          {"display", to_string(read)},
          {"response_status", failure::response_status_for(read)},
      }));
    } catch (const Json::exception&) {
      return error("Serde");
    }
  };
  ops["failure.UpstreamAttempt"] = [](const Value& input, CaseContext&) {
    return round_trip<failure::UpstreamAttempt>(input);
  };
  ops["failure.GatewayError"] = [](const Value& input, CaseContext&) {
    return round_trip<failure::GatewayError>(input);
  };
  ops["failure.GatewayKind"] = [](const Value& input, CaseContext&) {
    return round_trip<failure::GatewayKind>(input);
  };
  ops["failure.AttemptFailure::from_llm_error"] = [](const Value& input, CaseContext&) {
    const error::LlmError llm_error = llm_error_from_recipe(input.at("error"));
    Value classified = written(failure::AttemptFailure::from_llm_error(
        input.at("task").get_ref<const std::string&>(),
        input.at("model").get_ref<const std::string&>(), llm_error));
    if (std::holds_alternative<error::LlmError::TomlDecode>(llm_error.value)) {
      // The message holds toml's own wording, which is free text.
      classified.erase("message");
    }
    return ok(std::move(classified));
  };
  ops["failure.AttemptFailure::should_record"] = [](const Value& input, CaseContext&) {
    return ok(failure::AttemptFailure::should_record(llm_error_from_recipe(input)));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::failure") { run_area("failure", failure_ops()); }

} // namespace eros::llm::testing
