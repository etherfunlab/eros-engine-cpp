// SPDX-License-Identifier: MIT
#pragma once

// The part of the OpenRouter module that needs no network: the reply cleaner, and the provider
// error bodies.

#include "eros/llm/http_types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eros::llm::openrouter {

// Strips a leading markdown fence (and its language tag), then surrounding `"` and `「`/`」`, so a
// plain-text model output is preserved verbatim.
std::string clean_response(std::string_view raw);

// The marker prefix of the idle-watchdog error message. Failure classification recognises an idle
// timeout by it after the message has been stringified through the SSE layer's `Transport error:`
// wrapper into `LlmError::Stream`.
inline constexpr std::string_view STREAM_IDLE_TIMEOUT_MSG = "openrouter stream idle timeout";

// A provider error body, parsed into parts instead of flattened to a string.
struct ParsedErrorBody {
  // OpenRouter `error.code` (numeric) or Venice `error.code` (string), rendered as its JSON text
  // so a numeric `529` and a string `"MODEL_OVERLOADED"` stay distinguishable.
  std::optional<std::string> code = std::nullopt;
  // OpenRouter `metadata.error_type`, or the OpenAI-compatible `error.type`.
  std::optional<std::string> error_type = std::nullopt;
  // OpenRouter `metadata.provider_code`: the provider's own upstream code.
  std::optional<std::string> provider_code = std::nullopt;
  // Bounded, single-line, prompt-free.
  std::string message;

  // For call sites that have prose rather than an error envelope.
  static ParsedErrorBody message_only(std::string_view s);

  bool operator==(const ParsedErrorBody&) const = default;
};

// The message: `code` and the metadata are folded into it by `parse_error_body`; the named fields
// are a parallel view for the audit columns, not extra text.
std::string to_string(const ParsedErrorBody& body);

// Turns a raw provider error body into parts. Best-effort reads the OpenRouter
// `{"error":{code,message,metadata}}` envelope and keeps `code` (a JSON value, written as
// serde_json writes it: compact, keys sorted), `metadata.error_type` and `metadata.provider_code`,
// a length-capped `message`, and from a moderation `metadata` block `provider_name` and `reasons`.
// It drops `metadata.flagged_input`, an excerpt of the user's flagged prompt. It also reads
// Venice's OpenAI-compatible envelope and the bare `{"error": "..."}` string form. Any other body
// falls back to a length-capped preview.
ParsedErrorBody parse_error_body(std::string_view raw);

// `Retry-After` as whole seconds. The delta-seconds form is honoured; the HTTP-date form is
// nothing, as it is never resolved against a clock.
std::optional<std::uint32_t> retry_after_secs(const http::HeaderMap& headers);

} // namespace eros::llm::openrouter
