// SPDX-License-Identifier: MIT
#pragma once

// Structured LLM failure records: what the provider said, and where the path to it broke.

#include "eros/core/json.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace eros::llm::error {
struct LlmError;
}

namespace eros::llm::failure {

// One attempt where the provider spoke: it returned a status line, or a `200` body carrying an
// error envelope. `http_status` is a raw `u16` and never an enum: OpenRouter reports overload as
// `529` while Venice uses `429` and `503`, and the next provider will differ again.
struct UpstreamAttempt {
  // The `[tasks.*]` key for this call.
  std::string task;
  // Full config slug of the attempted model, `@provider` suffix retained.
  std::string model;
  // What the provider actually returned. `200` for a mid-stream error.
  std::uint16_t http_status = 0;
  // OpenRouter `error.code` / Venice `error.code`.
  std::optional<std::string> provider_code = std::nullopt;
  // OpenRouter `metadata.error_type`.
  std::optional<std::string> error_type = std::nullopt;
  // OpenRouter `metadata.provider_code`: the provider's own upstream code.
  std::optional<std::string> upstream_provider_code = std::nullopt;
  // Parsed from the `Retry-After` response header.
  std::optional<std::uint32_t> retry_after_s = std::nullopt;
  // Scrubbed, flattened, capped. Never carries prompt text.
  std::string message;

  bool operator==(const UpstreamAttempt&) const = default;
};

// Gateway-layer failure modes. The three timeouts stay distinct so that idle timeouts are visible
// in dashboards.
enum class GatewayKind : std::uint8_t {
  // Connect, queue or response-headers timeout.
  OpenTimeout,
  // One attempt's whole generation exceeded its cap.
  TotalTimeout,
  // The byte-level idle watchdog fired mid-stream.
  IdleTimeout,
  // Connection reset, TLS failure, SSE body interrupted.
  Transport,
  // A response arrived but could not be parsed.
  Decode,
  // Local misconfiguration (empty model slug, unresolvable provider).
  Config,
  // Chain-scoped: every candidate failed. Carries no `model`.
  ChainExhausted,
};

// Where the engine's path to the provider broke.
struct GatewayError {
  std::string task;
  // Absent when the failure precedes model selection, and on the chain-scoped `ChainExhausted`.
  std::optional<std::string> model = std::nullopt;
  GatewayKind kind = GatewayKind::Transport;
  std::string message;

  bool operator==(const GatewayError&) const = default;
};

// One failed attempt, routed to whichever column owns it. Untagged on the wire.
struct AttemptFailure {
  std::variant<UpstreamAttempt, GatewayError> value;

  // The single place an `LlmError` is classified into a home.
  static AttemptFailure from_llm_error(std::string_view task, std::string_view model,
                                       const error::LlmError& e);

  // Whether an `LlmError` belongs in either audit column at all: every one but a byte-BPE garble,
  // which is a content verdict (the call succeeded and was billed).
  static bool should_record(const error::LlmError& e);

  bool operator==(const AttemptFailure&) const = default;
};

void to_json(core::Json& j, GatewayKind value);
void from_json(const core::Json& j, GatewayKind& value);
void to_json(core::Json& j, const UpstreamAttempt& value);
void from_json(const core::Json& j, UpstreamAttempt& value);
void to_json(core::Json& j, const GatewayError& value);
void from_json(const core::Json& j, GatewayError& value);
void to_json(core::Json& j, const AttemptFailure& value);
void from_json(const core::Json& j, AttemptFailure& value);

// `5xx` is the provider's fault: a range test and not a list, so that an unrecognised `570`
// classifies without a code change.
bool is_upstream_status(std::uint16_t status);

// Every `5xx`, plus the two `4xx` that HTTP defines as try-again: `408 Request Timeout` and
// `429 Too Many Requests`.
bool is_retryable_status(std::uint16_t status);

// The status the engine returns downstream for this failure. An upstream status of `400` or more
// passes through verbatim, whatever it is; a lower one is not an error status at all and becomes
// `502`; a gateway timeout becomes `504`; everything else `502`.
std::uint16_t response_status_for(const AttemptFailure& f);

// The inner `message`, which is already bounded, scrubbed and single-line.
std::string to_string(const AttemptFailure& f);

} // namespace eros::llm::failure
