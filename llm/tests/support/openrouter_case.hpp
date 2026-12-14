// SPDX-License-Identifier: MIT
#pragma once

// What the `openrouter` golden ops share: the golden form of a chat response and of the error a
// call fails with, and the task a vision request without one reports. The shapes are described in
// `tools/llm-golden/src/ops/openrouter_execute.rs`.

#include "eros/core/json.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <expected>
#include <string>

namespace eros::llm::testing {

// `{"reply", "generation_id", "model", "served_hop", "usage", "finish_reason", "failures"}`,
// `null` for an absent field, the failures as serde writes them.
core::Value chat_response_golden(const openrouter::ChatResponse& response);

// `{"kind", "text"}`, and for a `Chain` the `failures` too.
core::Value llm_error_golden(const LlmError& error);

// `{"Ok": <chat response>}` or `{"Err": <error>}`.
core::Value chat_result_golden(const std::expected<openrouter::ChatResponse, LlmError>& result);

// The task a vision request with no task reports its failures under, as `execute_vision` tags
// them: a client with no key fails every candidate before the network.
std::string vision_task();

} // namespace eros::llm::testing
