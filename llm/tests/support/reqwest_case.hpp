// SPDX-License-Identifier: MIT
#pragma once

// The request of a `dep.reqwest.send`-shaped case (`tools/llm-golden/src/ops/dep_reqwest.rs`),
// sent through a client and answered as that op answers it. The areas that send requests share it.

#include "eros/core/json.hpp"
#include "eros/llm/http_client.hpp"
#include "eros/llm/http_error.hpp"

#include "support/golden_runner.hpp"

#include <expected>
#include <functional>

namespace eros::llm::testing {

// The name the generator gives an error's kind: `Builder`, `Request`, `Redirect`, ….
const char* kind_name(http::HttpError::Kind kind);

// `input.env_rewrite`: each variable the case's `env` set becomes its template with `{authority}`
// replaced by what follows the `://` of its value.
void rewrite_env(const core::Value& input);

// The request of `input` sent through the client `make_client` builds, and the reply read with
// `text()`: `{"status", "headers", "text"}`, or the error of `send()` or `text()`. The client is
// built inside the execution context it runs on, which must outlive it.
std::expected<core::Value, http::HttpError>
send_case_request(const core::Value& input, const std::function<http::Client()>& make_client);

// The op's outcome for `answer`: the value, or the error with its kind and Display text.
OpResult reqwest_outcome(std::expected<core::Value, http::HttpError> answer);

} // namespace eros::llm::testing
