// SPDX-License-Identifier: MIT
#pragma once

// The part of the OpenRouter module that needs no network: the reply cleaner, the provider error
// bodies, and the request and response types of the chat and vision calls.

#include "eros/core/json.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/model_config_fwd.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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

struct ChatMessage {
  std::string role;
  std::string content;

  bool operator==(const ChatMessage&) const = default;
};

void to_json(core::Json& j, const ChatMessage& value);
void from_json(const core::Json& j, ChatMessage& value);

struct ChatRequest {
  std::string model;
  // Ordered fallback chain (empty: no fallback). Singular-named despite being a list because the
  // chain resolves to one actually-served model per call: its entries are sequentially tried
  // candidates, not parallel fan-out.
  std::vector<std::string> fallback_model;
  std::vector<ChatMessage> messages;
  float temperature = 0.0F;
  // Optional sampling knobs, resolved from the task block. None on a field omits that wire param,
  // so a deployment that sets none produces a byte-identical body.
  model_config::Sampling sampling;
  std::uint32_t max_tokens = 0;
  // Opaque OpenRouter wire passthrough: the `user` field. The engine never inspects it; callers
  // hash PII out.
  std::optional<std::string> user = std::nullopt;
  // Opaque OpenRouter wire passthrough: the caller's session or conversation grouping id. Distinct
  // from the engine's URL-path `session_id`.
  std::optional<std::string> session_id = std::nullopt;
  // Opaque OpenRouter wire passthrough: analytics dimensions. Caps (at most 16 keys, a key at most
  // 64 chars, a value at most 512 chars) are enforced at the HTTP boundary, not here.
  std::optional<std::map<std::string, core::Value>> metadata = std::nullopt;
  // PDE-only: OpenRouter's `response_format` (a json_schema object, for example). None omits it.
  // Opaque passthrough; the caller builds the schema.
  std::optional<core::Value> response_format = std::nullopt;
  // The engine task this call serves (`chat_companion`, `pde_decision`, ...): config routing only,
  // never written to the wire. It selects which `[[providers.<name>.body]]` rules apply. None
  // matches no task-scoped rule; unscoped rules still apply.
  std::optional<std::string> task = std::nullopt;
};

// A one-shot multimodal request: a system prompt, and a user message whose `content` is a block
// array (one text block, one image_url). Used by the `chat_vision` describe stage and by the video
// prompt composer. `ChatMessage` stays text-only.
struct VisionRequest {
  std::string model;
  std::vector<std::string> fallback_model;
  std::string system_prompt;
  std::string image_url;
  // The user's own caption: the text block when it is not blank.
  std::optional<std::string> caption = std::nullopt;
  float temperature = 0.0F;
  std::uint32_t max_tokens = 0;
  // Optional sampling knobs. The describe call is an ordinary chat/completions request in every
  // respect but the shape of its `messages`.
  model_config::Sampling sampling;
  // The task the request runs under: it selects the provider body rules and tags the request's
  // failures. None is `chat_vision`. Never sent.
  std::optional<std::string> task = std::nullopt;
};

struct ChatResponse {
  std::string reply;
  // OpenRouter response `id`: an opaque generation handle.
  std::optional<std::string> generation_id = std::nullopt;
  // The model actually served, as the provider reported it (may differ from the request when a
  // fallback hit).
  std::optional<std::string> model = std::nullopt;
  // The chain entry that served, exactly as configured (`req.model` or one of
  // `req.fallback_model`, `@provider` suffix included). `model` cannot stand in for it: a provider
  // may report any id, including another hop's.
  std::optional<std::string> served_hop = std::nullopt;
  // OpenRouter's `usage` block: tokens and cost. Opaque to the engine; the caller reads what it
  // needs.
  std::optional<core::Value> usage = std::nullopt;
  // `finish_reason` of the first choice in the wire response; none when the provider omits it
  // (most normal completions). `"content_filter"` when Gemini or OpenAI cut a response short for
  // safety; callers can gate on it.
  std::optional<std::string> finish_reason = std::nullopt;
  // Every hop that failed before the served one. Populated on success too: a turn that recovered
  // on the second model still reports what the first one said.
  std::vector<failure::AttemptFailure> failures;
};

void from_json(const core::Json& j, ChatResponse& value);

// The `usage` block of a streamed completion.
struct UsageBlock {
  std::uint64_t prompt_tokens = 0;
  std::uint64_t completion_tokens = 0;
  std::uint64_t total_tokens = 0;
  // OpenRouter sometimes includes a `cost` field (USD), kept for callers that log it; the `done`
  // frame's `usage` schema only requires the three token counts. Not written when absent.
  std::optional<double> cost = std::nullopt;

  bool operator==(const UsageBlock&) const = default;
};

void to_json(core::Json& j, const UsageBlock& value);
void from_json(const core::Json& j, UsageBlock& value);

// One item of a streamed completion.
struct DeltaChunk {
  std::optional<std::string> content = std::nullopt;
  // Reasoning text from this frame, when the model streams it. Callers that render only `content`
  // ignore it.
  std::optional<std::string> reasoning = std::nullopt;
  std::optional<std::string> finish_reason = std::nullopt;
  std::optional<UsageBlock> usage = std::nullopt;
  std::optional<std::string> generation_id = std::nullopt;
  std::optional<std::string> model = std::nullopt;
};

} // namespace eros::llm::openrouter
