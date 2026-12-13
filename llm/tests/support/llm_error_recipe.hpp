// SPDX-License-Identifier: MIT
#pragma once

// An `LlmError` built from the recipe a case holds, and the error outcome it makes. The recipes are
// described in `tools/llm-golden/src/ops/error.rs`; the generator builds the same error from the
// same recipe, with a real request where the error is a `reqwest::Error`.

#include "eros/core/json.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/openrouter_types.hpp"

#include "support/golden_runner.hpp"

namespace eros::llm::testing {

// A `ParsedErrorBody` from `{"code"?, "error_type"?, "provider_code"?, "message"}`.
openrouter::ParsedErrorBody parsed_body_from_recipe(const core::Value& body);

// The `LlmError` a one-key recipe names. Throws `std::invalid_argument` for a recipe it does not
// know.
error::LlmError llm_error_from_recipe(const core::Value& recipe);

// The variant name of `error`, as the golden holds it.
std::string llm_error_kind(const error::LlmError& error);

// The error outcome of `error`: its variant name and its whole Display text.
OpResult llm_error_outcome(const error::LlmError& error);

// A `ParsedErrorBody` in golden form: `{"code", "error_type", "provider_code", "message"}`.
core::Value parsed_body_golden(const openrouter::ParsedErrorBody& body);

} // namespace eros::llm::testing
