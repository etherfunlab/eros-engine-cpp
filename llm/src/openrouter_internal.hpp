// SPDX-License-Identifier: MIT
#pragma once

// The crate-private items of the OpenRouter module's error handling and transport constants. Only
// the library's sources and tests include it.

#include "eros/core/json.hpp"
#include "eros/llm/decode_error.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>

namespace eros::llm::openrouter {

// Max TCP and TLS establishment time for any OpenRouter call.
inline constexpr std::chrono::nanoseconds CONNECT_TIMEOUT = std::chrono::seconds(5);
// How long an idle pooled connection is kept for reuse.
inline constexpr std::chrono::nanoseconds POOL_IDLE_TIMEOUT = std::chrono::seconds(300);
// Max gap between SSE bytes before a live stream is declared dead.
inline constexpr std::chrono::nanoseconds STREAM_IDLE_TIMEOUT = std::chrono::seconds(45);

// Max chars kept from a raw provider error body in ordinary logs.
inline constexpr std::size_t ERROR_PREVIEW_MAX = 200;

// Flattens newlines (`\r` and `\n` become the two characters `\r` and `\n`) and caps `s`, trimmed,
// at `ERROR_PREVIEW_MAX` chars, so that it is a single bounded log line. An ellipsis marks the cut.
std::string body_preview(std::string_view s);

// A 200 body that failed to decode as a chat or vision completion: if it is in fact an error
// envelope (an object with an `error` key), its scrubbed message as a `Provider` error, so that
// the candidate chain advances with a useful, redacted reason; otherwise the ordinary `Decode`
// error, whose text carries only a position, never the body.
error::LlmError decode_or_api_error(std::string_view body, DecodeError err);

// The body of a mid-stream provider error frame (a top-level `error` object on an otherwise-200
// stream). The `mid-stream error: ` marker is what tells it from a 200-body error envelope, where
// nothing was sent. `code` is nullptr when the frame has none.
ParsedErrorBody mid_stream_error_body(const core::Value* code, std::string_view message);

} // namespace eros::llm::openrouter
