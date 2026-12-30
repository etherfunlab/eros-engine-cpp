// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/companion.rs`: starting a chat, its history, its sessions, the two profiles,
// and the prompt-trait and audit fields the send routes share with it.

#include "app_state.hpp"
#include "error.hpp"
#include "http/router.hpp"
#include "routes/views.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <expected>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::routes {

// Per-request prompt-injection limits.
inline constexpr std::size_t MAX_PROMPT_TRAITS = 8;
inline constexpr std::size_t MAX_PROMPT_TRAIT_TEXT_CHARS = 2000;
inline constexpr std::size_t MAX_PROMPT_TRAIT_TAG_LEN = 32;

// Audit caps.
inline constexpr std::size_t MAX_LLM_AUDIT_STRING_CHARS = 256;
inline constexpr std::size_t MAX_LLM_AUDIT_METADATA_KEYS = 16;
inline constexpr std::size_t MAX_LLM_AUDIT_METADATA_KEY_CHARS = 64;
inline constexpr std::size_t MAX_LLM_AUDIT_METADATA_VALUE_CHARS = 512;

// `StartChatRequest`.
struct StartChatRequest {
  std::optional<core::Uuid> instance_id;
  std::optional<core::Uuid> genome_id;
  std::optional<bool> is_demo;
  // `"text"` (the default) or `"voice"`.
  std::optional<std::string> channel;
  std::optional<bool> force_new;

  bool operator==(const StartChatRequest&) const = default;
};

StartChatRequest read_start_chat_request(core::json::JsonReader& reader);

// `StartChatResponse`, as its derived `Serialize` writes it.
struct StartChatResponse {
  core::Uuid session_id;
  core::Uuid instance_id;
  // None for a BYOC instance.
  std::optional<std::string> persona_name;
  bool is_new = false;
};

std::string to_json_text(const StartChatResponse& response);

// `PromptTraitDto`: a caller-supplied prompt fragment.
struct PromptTraitDto {
  std::string tag;
  std::string text;

  bool operator==(const PromptTraitDto&) const = default;
};

PromptTraitDto read_prompt_trait_dto(core::json::JsonReader& reader);
// `Option<Vec<PromptTraitDto>>`.
std::optional<std::vector<PromptTraitDto>>
read_optional_prompt_traits(core::json::JsonReader& reader);
core::Value to_value(const PromptTraitDto& dto);

// `LlmAuditDto`: the OpenRouter audit passthrough.
struct LlmAuditDto {
  std::optional<std::string> user;
  std::optional<std::string> session_id;
  std::optional<std::map<std::string, core::Value>> metadata;

  bool operator==(const LlmAuditDto&) const = default;
};

LlmAuditDto read_llm_audit_dto(core::json::JsonReader& reader);
core::Value to_value(const LlmAuditDto& dto);

// Whether `text` holds a character that would break a single-line rendering: a control
// (`char::is_control`: C0, DEL, C1) or the line or paragraph separator. The check of a prompt
// trait's text, an item name, an outfit and an action's free text.
bool breaks_line(std::string_view text);

// `validate_prompt_traits`: the traits as the prompt takes them, each text trimmed. Every refusal
// is a `BadRequest` naming the first offence.
std::expected<std::vector<core::PromptTrait>, AppError>
validate_prompt_traits(std::span<const PromptTraitDto> dtos);

// `validate_llm_audit`: none when absent; a `BadRequest` naming the first cap exceeded.
std::expected<std::optional<core::LlmAudit>, AppError>
validate_llm_audit(std::optional<LlmAuditDto> dto);

// `ResolvedSession`.
struct ResolvedSession {
  core::Uuid session_id;
  core::Uuid instance_id;
  std::optional<std::string> persona_name;
  // Whether this call created the session.
  bool is_new = false;

  bool operator==(const ResolvedSession&) const = default;
};

// `resolve_or_create_session`: the channel, then the instance (the explicit one, owned by
// `user_id`; else the user's active instance of the genome, created when there is none), then the
// latest live session of the channel resumed, or a new one created.
boost::asio::awaitable<std::expected<ResolvedSession, AppError>>
resolve_or_create_session(AppState state, core::Uuid user_id, StartChatRequest req);

// `require_session_for_user`: the session, owned by `user_id`: `NotFound` when there is none or it
// is archived, `Forbidden` when it is another user's.
boost::asio::awaitable<std::expected<store::repo::chat::ChatSession, AppError>>
require_session_for_user(AppState state, core::Uuid session_id, core::Uuid user_id);

// `ImageRequestPayloadResponse`: an `image_request` frame rebuilt from what its turn stored.
struct ImageRequestPayloadResponse {
  core::Uuid message_id;
  // The prompt in padded standard base64.
  std::string composed_prompt;
  // Each omitted when none.
  std::optional<std::string> image_ref;
  std::optional<std::string> aspect_ratio;
  std::optional<ImageCompanion> companion;

  bool operator==(const ImageRequestPayloadResponse&) const = default;
};

void write(core::json::StructWriter& w, const ImageRequestPayloadResponse& payload);

// `image_request_payload`: from the row's `metadata.image` and the prompt on its compose event.
// `NotFound` when the row is no image turn or the prompt was never recorded.
boost::asio::awaitable<std::expected<ImageRequestPayloadResponse, AppError>>
image_request_payload(AppState state, core::Uuid session_id, store::repo::chat::ChatMessage msg);

// `companion::router()`, behind the authenticated tree's layers.
void companion(http::Router& router, const AppState& state);

} // namespace eros::server::routes
