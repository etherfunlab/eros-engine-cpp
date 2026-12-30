// SPDX-License-Identifier: MIT
#pragma once

// The crate-private items of the OpenRouter module: its error handling, its transport constants,
// the wire request and the body rules. Only the library's sources and tests include it.

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/http_error.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::openrouter {

// Max TCP and TLS establishment time for any OpenRouter call.
inline constexpr std::chrono::nanoseconds CONNECT_TIMEOUT = std::chrono::seconds(5);
// How long an idle pooled connection is kept for reuse.
inline constexpr std::chrono::nanoseconds POOL_IDLE_TIMEOUT = std::chrono::seconds(300);
// Max gap between SSE bytes before a live stream is declared dead.
inline constexpr std::chrono::nanoseconds STREAM_IDLE_TIMEOUT = std::chrono::seconds(45);

// OpenRouter's canonical chat-completions URL.
inline constexpr std::string_view BASE_URL = "https://openrouter.ai/api/v1/chat/completions";

// The task a `VisionRequest` runs under when it names none: the describe pre-stage.
inline constexpr std::string_view VISION_TASK = "chat_vision";

// Max chars kept from a raw provider error body in ordinary logs.
inline constexpr std::size_t ERROR_PREVIEW_MAX = 200;

// Flattens newlines (`\r` and `\n` become the two characters `\r` and `\n`) and caps `s`, trimmed,
// at `ERROR_PREVIEW_MAX` chars, so that it is a single bounded log line. An ellipsis marks the cut.
std::string body_preview(std::string_view s);

// A 200 body that failed to decode as a chat or vision completion: if it is in fact an error
// envelope (an object with an `error` key), its scrubbed message as a `Provider` error, so that
// the candidate chain advances with a useful, redacted reason; otherwise the ordinary `Decode`
// error, whose text carries only a position, never the body.
error::LlmError decode_or_api_error(std::string_view body, core::json::DecodeError err);

// The body of a mid-stream provider error frame (a top-level `error` object on an otherwise-200
// stream). The `mid-stream error: ` marker is what tells it from a 200-body error envelope, where
// nothing was sent. `code` is nullptr when the frame has none.
ParsedErrorBody mid_stream_error_body(const core::Value* code, std::string_view message);

// BYOK hops drop the URL from transport errors: an end user's endpoint may carry its key in the
// query string.
http::HttpError strip_url(http::HttpError e, bool byok);

// True when `rule` applies to a call serving `task`: no `tasks` list applies always; a task-scoped
// rule requires an exact, case-sensitive name match.
bool rule_matches(const model_config::BodyRule& rule, const std::optional<std::string_view>& task);

// Merges every matching rule's params into the wire body `body` (an object): top-level shallow, in
// declaration order, the later one wins, and the merged params win over the engine-built fields.
// The structural keys (`model`, `messages`, `stream`) are refused at boot.
void apply_body_rules(core::Value& body, std::span<const model_config::BodyRule> rules,
                      const std::optional<std::string_view>& task);

// `Value::from(f32)`: the float widened to a double, `null` when it is not finite. This is the
// number a float becomes wherever upstream builds a `serde_json::Value` from it, where serde_json
// writes `0.7f` as `0.699999988079071`.
core::Value f32_value(float x);

// The OpenRouter wire body for one vision attempt against `model`, as upstream's hand-built
// `Value`: keys in byte order, every float widened. A non-blank `caption` becomes the text block;
// otherwise a default describe instruction is used.
core::Value build_vision_body(const VisionRequest& req, std::string_view model);

// The chat-completions request as it goes on the wire. Borrows what it points at.
struct WireRequest {
  std::string_view model;
  const std::vector<ChatMessage>* messages;
  float temperature;
  model_config::Sampling sampling;
  std::uint32_t max_tokens;
  bool stream;
  std::optional<std::string_view> user;
  std::optional<std::string_view> session_id;
  const std::map<std::string, core::Value>* metadata;
  const core::Value* response_format;

  // Strips the OpenRouter-specific fields for a custom endpoint: custom providers receive a strict
  // OpenAI chat-completions subset. A field added to the wire request needs a decision here.
  [[nodiscard]] WireRequest for_endpoint(bool custom_endpoint) &&;

  // `serde_json::to_string`: the fields in declaration order, `temperature` and the sampling
  // knobs as an `f32` is written, an unset optional field and a false `stream` left out.
  [[nodiscard]] std::string json_text() const;

  // `serde_json::to_value`: an object, so its keys are in byte order and a float is the widened
  // `f32` (`f32_value`); the form the body rules merge into.
  [[nodiscard]] core::Value to_value() const;
};

} // namespace eros::llm::openrouter

namespace eros::llm::detail {

// What the tests reach of the client's private items: `execute_stream` with an idle bound of
// their own, so that an idle timeout fires in milliseconds.
struct StreamProbe {
  static boost::asio::awaitable<std::expected<openrouter::DeltaStream, LlmError>>
  execute_stream_with_idle(const openrouter::OpenRouterClient& client, openrouter::ChatRequest req,
                           std::chrono::nanoseconds idle) {
    std::string model = req.model;
    return openrouter::OpenRouterClient::open_stream(client, std::move(req), std::move(model),
                                                     idle);
  }
};

} // namespace eros::llm::detail
