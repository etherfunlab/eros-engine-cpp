// SPDX-License-Identifier: MIT
#include "routes/companion.hpp"

#include "dto.hpp"
#include "http/extract.hpp"
#include "http/response.hpp"
#include "routes/router.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/text.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/beast/http/verb.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
namespace chat = store::repo::chat;
namespace persona = store::repo::persona;
using core::json::JsonReader;

std::optional<core::Uuid> read_optional_uuid(JsonReader& r) {
  return dto::optional(r, core::json::read_uuid);
}

std::optional<bool> read_optional_bool(JsonReader& r) {
  return dto::optional(r, [](JsonReader& v) { return v.read_bool(); });
}

std::optional<std::string> read_optional_string(JsonReader& r) {
  return dto::optional(r, [](JsonReader& v) { return v.read_string(); });
}

// `char::is_control`: the C0 and C1 controls and DEL.
bool is_control(char32_t c) { return c < 0x20 || (c >= 0x7F && c <= 0x9F); }

// A control, or the line and paragraph separators, which start a new line too.
bool breaks_line(std::string_view text) {
  std::size_t pos = 0;
  while (pos < text.size()) {
    const char32_t c = core::next_char(text, pos);
    if (is_control(c) || c == U'\u2028' || c == U'\u2029') {
      return true;
    }
  }
  return false;
}

// `POST /comp/chat/start`.
asio::awaitable<http::Response> start_chat(AppState state, http::Request request) {
  auto body = co_await http::json_body(request);
  if (!body) {
    co_return http::rejection_response(std::move(body.error()));
  }
  auto req = http::decode_json(*body, &read_start_chat_request);
  if (!req) {
    co_return http::rejection_response(std::move(req.error()));
  }
  // `require_auth` sets the user on every request of the authenticated tree, before the handler.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  const core::Uuid user_id = *request.user;
  auto resolved = co_await resolve_or_create_session(std::move(state), user_id, std::move(*req));
  if (!resolved) {
    co_return into_response(resolved.error());
  }
  co_return http::json_response(200, to_json_text(StartChatResponse{
                                         .session_id = resolved->session_id,
                                         .instance_id = resolved->instance_id,
                                         .persona_name = std::move(resolved->persona_name),
                                         .is_new = resolved->is_new,
                                     }));
}

} // namespace

StartChatRequest read_start_chat_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 5> kFields{
      "instance_id", "genome_id", "is_demo", "channel", "force_new",
  };
  // `instance_id` and `genome_id` are `Option`s without `#[serde(default)]`: missing from a map
  // they are none, short of a sequence they are refused.
  static constexpr std::array kDefaults{false, false, true, true, true};
  std::optional<std::optional<core::Uuid>> instance_id;
  std::optional<std::optional<core::Uuid>> genome_id;
  std::optional<std::optional<bool>> is_demo;
  std::optional<std::optional<std::string>> channel;
  std::optional<std::optional<bool>> force_new;
  dto::read_struct(reader, "struct StartChatRequest", kFields, kDefaults, false,
                   [&](std::size_t i) {
                     switch (i) {
                     case 0:
                       instance_id = read_optional_uuid(reader);
                       break;
                     case 1:
                       genome_id = read_optional_uuid(reader);
                       break;
                     case 2:
                       is_demo = read_optional_bool(reader);
                       break;
                     case 3:
                       channel = read_optional_string(reader);
                       break;
                     default:
                       force_new = read_optional_bool(reader);
                       break;
                     }
                   });
  return StartChatRequest{
      .instance_id = instance_id.value_or(std::nullopt),
      .genome_id = genome_id.value_or(std::nullopt),
      .is_demo = is_demo.value_or(std::nullopt),
      .channel = channel.value_or(std::nullopt),
      .force_new = force_new.value_or(std::nullopt),
  };
}

std::string to_json_text(const StartChatResponse& response) {
  core::json::StructWriter w;
  w.begin_object()
      .field("session_id")
      .value(response.session_id.to_string())
      .field("instance_id")
      .value(response.instance_id.to_string())
      .field("persona_name")
      .value(response.persona_name)
      .field("is_new")
      .value(response.is_new)
      .end_object();
  return std::move(w).text();
}

PromptTraitDto read_prompt_trait_dto(JsonReader& reader) {
  static constexpr std::array<std::string_view, 2> kFields{"tag", "text"};
  static constexpr std::array kDefaults{false, false};
  std::optional<std::string> tag;
  std::optional<std::string> text;
  dto::read_struct(reader, "struct PromptTraitDto", kFields, kDefaults, false,
                   [&](std::size_t i) { (i == 0 ? tag : text) = reader.read_string(); });
  if (!tag) {
    reader.missing_field("tag");
  }
  if (!text) {
    reader.missing_field("text");
  }
  return PromptTraitDto{.tag = std::move(*tag), .text = std::move(*text)};
}

core::Value to_value(const PromptTraitDto& dto) {
  return core::Value{{"tag", dto.tag}, {"text", dto.text}};
}

LlmAuditDto read_llm_audit_dto(JsonReader& reader) {
  static constexpr std::array<std::string_view, 3> kFields{"user", "session_id", "metadata"};
  static constexpr std::array kDefaults{true, true, true};
  std::optional<std::optional<std::string>> user;
  std::optional<std::optional<std::string>> session_id;
  std::optional<std::optional<std::map<std::string, core::Value>>> metadata;
  dto::read_struct(reader, "struct LlmAuditDto", kFields, kDefaults, false, [&](std::size_t i) {
    if (i == 0) {
      user = read_optional_string(reader);
    } else if (i == 1) {
      session_id = read_optional_string(reader);
    } else {
      // `serde_json::Map`: a later duplicate key replaces the earlier.
      metadata = dto::optional(reader, [](JsonReader& r) {
        r.begin_object("a map");
        std::map<std::string, core::Value> out;
        while (auto key = r.next_key()) {
          out.insert_or_assign(std::move(*key), r.read_value());
        }
        return out;
      });
    }
  });
  return LlmAuditDto{
      .user = user.value_or(std::nullopt),
      .session_id = session_id.value_or(std::nullopt),
      .metadata = metadata.value_or(std::nullopt),
  };
}

core::Value to_value(const LlmAuditDto& dto) {
  core::Value out = core::Value::object();
  out["user"] = dto.user ? core::Value(*dto.user) : core::Value(nullptr);
  out["session_id"] = dto.session_id ? core::Value(*dto.session_id) : core::Value(nullptr);
  if (dto.metadata) {
    core::Value metadata = core::Value::object();
    for (const auto& [key, value] : *dto.metadata) {
      metadata[key] = value;
    }
    out["metadata"] = std::move(metadata);
  } else {
    out["metadata"] = nullptr;
  }
  return out;
}

std::expected<std::vector<core::PromptTrait>, AppError>
validate_prompt_traits(std::span<const PromptTraitDto> dtos) {
  if (dtos.size() > MAX_PROMPT_TRAITS) {
    return std::unexpected(
        AppError::bad_request(std::format("too many prompt_traits (max {})", MAX_PROMPT_TRAITS)));
  }
  std::vector<core::PromptTrait> out;
  out.reserve(dtos.size());
  for (std::size_t i = 0; i < dtos.size(); ++i) {
    const PromptTraitDto& dto = dtos[i];
    if (dto.tag.empty() || dto.tag.size() > MAX_PROMPT_TRAIT_TAG_LEN) {
      return std::unexpected(AppError::bad_request(
          std::format("prompt_traits[{}].tag must be 1..={} chars", i, MAX_PROMPT_TRAIT_TAG_LEN)));
    }
    if (!std::ranges::all_of(dto.tag, [](char c) {
          return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        })) {
      return std::unexpected(
          AppError::bad_request(std::format("prompt_traits[{}].tag must match [a-z0-9_]+", i)));
    }
    const std::string_view trimmed = core::trim(dto.text);
    if (trimmed.empty()) {
      return std::unexpected(
          AppError::bad_request(std::format("prompt_traits[{}].text must not be blank", i)));
    }
    if (core::char_count(trimmed) > MAX_PROMPT_TRAIT_TEXT_CHARS) {
      return std::unexpected(AppError::bad_request(std::format(
          "prompt_traits[{}].text exceeds {} chars after trim", i, MAX_PROMPT_TRAIT_TEXT_CHARS)));
    }
    // The untrimmed text: no character may break the single-line bullet.
    if (breaks_line(dto.text)) {
      return std::unexpected(AppError::bad_request(std::format(
          "prompt_traits[{}].text must not contain line-break or control characters", i)));
    }
    out.push_back(core::PromptTrait{.tag = dto.tag, .text = std::string{trimmed}});
  }
  return out;
}

std::expected<std::optional<core::LlmAudit>, AppError>
validate_llm_audit(std::optional<LlmAuditDto> dto) {
  if (!dto) {
    return std::nullopt;
  }
  if (dto->user && core::char_count(*dto->user) > MAX_LLM_AUDIT_STRING_CHARS) {
    return std::unexpected(AppError::bad_request(
        std::format("audit.user exceeds {} chars", MAX_LLM_AUDIT_STRING_CHARS)));
  }
  if (dto->session_id && core::char_count(*dto->session_id) > MAX_LLM_AUDIT_STRING_CHARS) {
    return std::unexpected(AppError::bad_request(
        std::format("audit.session_id exceeds {} chars", MAX_LLM_AUDIT_STRING_CHARS)));
  }
  if (dto->metadata) {
    if (dto->metadata->size() > MAX_LLM_AUDIT_METADATA_KEYS) {
      return std::unexpected(AppError::bad_request(
          std::format("audit.metadata exceeds {} keys", MAX_LLM_AUDIT_METADATA_KEYS)));
    }
    for (const auto& [k, v] : *dto->metadata) {
      if (k.empty() || core::char_count(k) > MAX_LLM_AUDIT_METADATA_KEY_CHARS) {
        return std::unexpected(AppError::bad_request(std::format(
            "audit.metadata key length must be 1..={}", MAX_LLM_AUDIT_METADATA_KEY_CHARS)));
      }
      if (!std::ranges::all_of(k, [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '_' || c == '.' || c == '-';
          })) {
        return std::unexpected(AppError::bad_request(
            std::format("audit.metadata key '{}' must match [A-Za-z0-9_.-]", k)));
      }
      if (!v.is_string()) {
        return std::unexpected(
            AppError::bad_request(std::format("audit.metadata['{}'] must be a string value", k)));
      }
      if (core::char_count(v.get_ref<const std::string&>()) > MAX_LLM_AUDIT_METADATA_VALUE_CHARS) {
        return std::unexpected(AppError::bad_request(std::format(
            "audit.metadata['{}'] exceeds {} chars", k, MAX_LLM_AUDIT_METADATA_VALUE_CHARS)));
      }
    }
  }
  return core::LlmAudit{
      .user = std::move(dto->user),
      .session_id = std::move(dto->session_id),
      .metadata = std::move(dto->metadata),
  };
}

asio::awaitable<std::expected<ResolvedSession, AppError>>
resolve_or_create_session(AppState state, core::Uuid user_id, StartChatRequest req) {
  std::string channel;
  if (!req.channel || *req.channel == "text") {
    channel = "text";
  } else if (*req.channel == "voice") {
    channel = "voice";
  } else {
    co_return std::unexpected(
        AppError::bad_request(std::format("invalid channel: {}", *req.channel)));
  }

  core::Uuid instance_id;
  std::optional<std::string> persona_name;
  if (req.instance_id) {
    auto gate = co_await persona::load_instance_gate(state.pool, *req.instance_id);
    if (!gate) {
      co_return std::unexpected(AppError::sqlx(gate.error()));
    }
    if (!*gate) {
      co_return std::unexpected(AppError::not_found("instance not found"));
    }
    if ((*gate)->owner_uid != user_id) {
      co_return std::unexpected(AppError::forbidden("instance not owned by this user"));
    }
    instance_id = *req.instance_id;
    persona_name = std::move((*gate)->genome_name);
  } else {
    if (!req.genome_id) {
      co_return std::unexpected(AppError::bad_request("missing genome_id (or instance_id)"));
    }
    // Upstream reads the two at once; neither depends on the other.
    auto gate = co_await persona::get_genome_gate(state.pool, *req.genome_id);
    if (!gate) {
      co_return std::unexpected(AppError::sqlx(gate.error()));
    }
    auto existing = co_await persona::find_active_instance(state.pool, *req.genome_id, user_id);
    if (!existing) {
      co_return std::unexpected(AppError::sqlx(existing.error()));
    }
    if (!*gate) {
      co_return std::unexpected(AppError::not_found("genome not found"));
    }
    if (*existing) {
      instance_id = **existing;
    } else {
      // Creates the instance, or sets an archived one back to active.
      auto ensured = co_await persona::ensure_active_instance(state.pool, *req.genome_id, user_id);
      if (!ensured) {
        co_return std::unexpected(AppError::sqlx(ensured.error()));
      }
      instance_id = *ensured;
    }
    persona_name = std::move((*gate)->name);
  }

  std::optional<chat::ChatSession> resumed;
  if (!req.force_new.value_or(false)) {
    auto latest = co_await chat::resume_latest_session(state.pool, user_id, instance_id, channel);
    if (!latest) {
      co_return std::unexpected(AppError::sqlx(latest.error()));
    }
    resumed = std::move(*latest);
  }
  if (resumed) {
    co_return ResolvedSession{
        .session_id = resumed->id,
        .instance_id = instance_id,
        .persona_name = std::move(persona_name),
        .is_new = false,
    };
  }
  core::Value metadata = core::Value::object();
  if (req.is_demo.value_or(false)) {
    metadata["is_demo"] = true;
  }
  auto created = co_await chat::create_session_with_metadata(state.pool, user_id, instance_id,
                                                             std::move(metadata), channel);
  if (!created) {
    co_return std::unexpected(AppError::sqlx(created.error()));
  }
  co_return ResolvedSession{
      .session_id = created->id,
      .instance_id = instance_id,
      .persona_name = std::move(persona_name),
      .is_new = true,
  };
}

void companion(http::Router& router, const AppState& state) {
  router.add(
      boost::beast::http::verb::post, "/comp/chat/start",
      [state](http::Request request) { return start_chat(state, std::move(request)); },
      authenticated(state));
}

} // namespace eros::server::routes
