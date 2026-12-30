// SPDX-License-Identifier: MIT
#include "routes/companion.hpp"

#include "dto.hpp"
#include "http/extract.hpp"
#include "http/query.hpp"
#include "http/response.hpp"
#include "routes/receipts.hpp"
#include "routes/router.hpp"
#include "routes/views.hpp"

#include "eros/core/base64.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/store/repo/character_insight.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/human_insight.hpp"
#include "eros/store/repo/image_events.hpp"
#include "eros/store/repo/persona.hpp"
#include "eros/store/repo/session_archive.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/beast/http/verb.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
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
using core::json::StructWriter;

// `require_auth` sets the user on every request of the authenticated tree, before the handler.
core::Uuid user_of(const http::Request& request) {
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  return *request.user;
}

std::optional<core::Uuid> read_optional_uuid(JsonReader& r) {
  return dto::optional(r, core::json::read_uuid);
}

// `char::is_control`: the C0 and C1 controls and DEL.
bool is_control(char32_t c) { return c < 0x20 || (c >= 0x7F && c <= 0x9F); }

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
  const core::Uuid user_id = user_of(request);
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

// `object.get(key)`: null for a null or for anything but an object, as for a key it does not have.
const core::Value* member(const core::Value* object, std::string_view key) {
  if (object == nullptr || !object->is_object()) {
    return nullptr;
  }
  const auto found = object->find(key);
  return found == object->end() ? nullptr : &*found;
}

// `object.get(key).and_then(|v| v.as_str())`.
const std::string* text_member(const core::Value* object, std::string_view key) {
  const core::Value* value = member(object, key);
  return value != nullptr && value->is_string() ? &value->get_ref<const std::string&>() : nullptr;
}

std::optional<std::string> owned(const std::string* text) {
  return text == nullptr ? std::nullopt : std::optional(*text);
}

const core::Value* metadata_of(const chat::ChatMessage& m) {
  return m.metadata ? &*m.metadata : nullptr;
}

HistoryMarks marks_of(chat::ChatMessage& m, PageReceipts& receipts) {
  const core::Value* metadata = metadata_of(m);
  HistoryMarks marks;
  marks.take(receipts, m.id);
  marks.image = member(metadata, "image") != nullptr;
  if (const std::string* anchor = text_member(metadata, "reply_to_message_id")) {
    marks.reply_to_message_id = core::Uuid::parse(*anchor);
  }
  marks.user_message_id = m.user_message_id;
  if (const core::Value* action = member(metadata, "action")) {
    marks.action = UserActionView::from_metadata_action(*action);
  }
  marks.reaction = reaction_view(std::move(m.reaction), m.reacted_at);
  if (const std::string* occasion = text_member(metadata, "proactive")) {
    marks.occasion = GreetingOccasion_from_name(*occasion);
  }
  marks.speaker_session_id = m.speaker_session_id;
  return marks;
}

// `ChatHistoryEntry`.
void write_entry(StructWriter& w, chat::ChatMessage m, PageReceipts& receipts) {
  w.begin_object()
      .field("id")
      .value(m.id.to_string())
      .field("role")
      .value(m.role)
      .field("content")
      .value(m.content)
      .field("sent_at")
      .value(core::format_rfc3339(m.sent_at))
      // Upstream dropped the column and kept the field, always null.
      .field("extracted_facts")
      .value(nullptr);
  if (m.channel) {
    w.field("channel").value(*m.channel);
  }
  if (m.read_at) {
    w.field("read_at").value(core::format_rfc3339(*m.read_at));
  }
  write_fields(w, marks_of(m, receipts));
  w.end_object();
}

struct HistoryQuery {
  std::optional<std::int64_t> limit;
  std::optional<std::int64_t> offset;
};

// `GET /comp/chat/{session_id}/history`.
asio::awaitable<http::Response> get_history(AppState state, http::Request request) {
  const auto session_id = http::path_uuid(request, "session_id");
  if (!session_id) {
    co_return http::rejection_response(session_id.error());
  }
  const auto query = http::read_query(request, http::query_field("limit", &HistoryQuery::limit),
                                      http::query_field("offset", &HistoryQuery::offset));
  if (!query) {
    co_return http::rejection_response(query.error());
  }
  const auto session = co_await require_session_for_user(state, *session_id, user_of(request));
  if (!session) {
    co_return into_response(session.error());
  }
  const std::int64_t limit = std::clamp<std::int64_t>(query->limit.value_or(20), 1, 50);
  const std::int64_t offset = std::max<std::int64_t>(query->offset.value_or(0), 0);
  auto rows = co_await chat::history(state.pool, *session_id, limit, offset);
  if (!rows) {
    co_return into_response(AppError::sqlx(rows.error()));
  }
  std::vector<core::Uuid> ids;
  ids.reserve(rows->size());
  for (const chat::ChatMessage& m : *rows) {
    ids.push_back(m.id);
  }
  auto receipts = co_await page_receipts(state.pool, std::move(ids), session->channel == "group");
  if (!receipts) {
    co_return into_response(receipts.error());
  }
  StructWriter w;
  w.begin_object().field("session_id").value(session_id->to_string()).field("messages");
  w.begin_array();
  for (chat::ChatMessage& m : *rows) {
    write_entry(w, std::move(m), *receipts);
  }
  w.end_array().field("total").value(rows->size()).end_object();
  co_return http::json_response(200, std::move(w).text());
}

// `GET /comp/chat/{session_id}/messages/{message_id}/image-request`.
asio::awaitable<http::Response> get_image_request_payload(AppState state, http::Request request) {
  const auto ids = http::path_uuids(request, "session_id", "message_id");
  if (!ids) {
    co_return http::rejection_response(ids.error());
  }
  const auto [session_id, message_id] = *ids;
  const auto session = co_await require_session_for_user(state, session_id, user_of(request));
  if (!session) {
    co_return into_response(session.error());
  }
  auto msg = co_await chat::message_by_id_in_session(state.pool, session_id, message_id);
  if (!msg) {
    co_return into_response(AppError::sqlx(msg.error()));
  }
  if (!*msg) {
    co_return into_response(AppError::not_found("no such message"));
  }
  const auto payload =
      co_await image_request_payload(std::move(state), session_id, std::move(**msg));
  if (!payload) {
    co_return into_response(payload.error());
  }
  StructWriter w;
  write(w, *payload);
  co_return http::json_response(200, std::move(w).text());
}

// The `user_id` of the path, which must be the caller's own.
std::expected<core::Uuid, http::Response> own_user_id(const http::Request& request) {
  auto user_id = http::path_uuid(request, "user_id");
  if (!user_id) {
    return std::unexpected(http::rejection_response(std::move(user_id.error())));
  }
  if (*user_id != user_of(request)) {
    return std::unexpected(into_response(AppError::forbidden("not your data")));
  }
  return *user_id;
}

// `GET /comp/chat/{user_id}/sessions`.
asio::awaitable<http::Response> list_sessions(AppState state, http::Request request) {
  auto user_id = own_user_id(request);
  if (!user_id) {
    co_return std::move(user_id.error());
  }
  const auto sessions = co_await chat::list_sessions(state.pool, *user_id);
  if (!sessions) {
    co_return into_response(AppError::sqlx(sessions.error()));
  }
  StructWriter w;
  w.begin_object().field("user_id").value(user_id->to_string()).field("sessions").begin_array();
  for (const chat::ChatSession& s : *sessions) {
    w.begin_object().field("session_id").value(s.id.to_string()).field("instance_id");
    if (s.instance_id) {
      w.value(s.instance_id->to_string());
    } else {
      w.value(nullptr);
    }
    w.field("is_converted")
        .value(s.is_converted)
        .field("last_active_at")
        .value(core::format_rfc3339(s.last_active_at))
        .field("channel")
        .value(s.channel)
        .end_object();
  }
  w.end_array().end_object();
  co_return http::json_response(200, std::move(w).text());
}

void write_list(StructWriter& w, std::string_view name, const std::vector<std::string>& items) {
  w.field(name).begin_array();
  for (const std::string& item : items) {
    w.value(item);
  }
  w.end_array();
}

std::optional<std::string> instant(const std::optional<core::Timestamp>& at) {
  return at ? std::optional(core::format_rfc3339(*at)) : std::nullopt;
}

// `GET /comp/user/{user_id}/profile`. A user with no row yet has nulls and empty lists.
asio::awaitable<http::Response> get_profile(AppState state, http::Request request) {
  auto user_id = own_user_id(request);
  if (!user_id) {
    co_return std::move(user_id.error());
  }
  auto loaded = co_await store::repo::human_insight::load(state.pool, *user_id);
  if (!loaded) {
    co_return into_response(AppError::sqlx(loaded.error()));
  }
  std::optional<core::Timestamp> updated_at;
  store::repo::human_insight::HumanInsightsRow row;
  if (*loaded) {
    row = std::move(**loaded);
    updated_at = row.updated_at;
  }
  StructWriter w;
  w.begin_object()
      .field("user_id")
      .value(user_id->to_string())
      .field("occupation")
      .value(row.occupation)
      .field("mbti_guess")
      .value(row.mbti_guess)
      .field("love_values")
      .value(row.love_values)
      .field("emotional_needs")
      .value(row.emotional_needs)
      .field("life_rhythm")
      .value(row.life_rhythm);
  write_list(w, "interests", row.interests);
  write_list(w, "personality_traits", row.personality_traits);
  write_list(w, "deal_breakers", row.deal_breakers);
  w.field("education")
      .value(row.education)
      .field("education_level")
      .value(row.education_level)
      .field("education_status")
      .value(row.education_status)
      .field("family")
      .value(row.family)
      .field("relationship_history")
      .value(row.relationship_history)
      .field("social_pattern")
      .value(row.social_pattern)
      .field("future_plans")
      .value(row.future_plans)
      .field("finance_status")
      .value(row.finance_status);
  write_list(w, "kinks", row.kinks);
  w.field("ideology")
      .value(row.ideology)
      .field("mental_health")
      .value(row.mental_health)
      .field("updated_at")
      .value(instant(updated_at))
      .end_object();
  co_return http::json_response(200, std::move(w).text());
}

// `GET /comp/instance/{instance_id}/profile`, for the owner of an active instance. An instance
// with no row yet has nulls and empty lists.
asio::awaitable<http::Response> get_character_profile(AppState state, http::Request request) {
  const auto instance_id = http::path_uuid(request, "instance_id");
  if (!instance_id) {
    co_return http::rejection_response(instance_id.error());
  }
  const auto gate = co_await persona::load_instance_gate(state.pool, *instance_id);
  if (!gate) {
    co_return into_response(AppError::sqlx(gate.error()));
  }
  if (!*gate) {
    co_return into_response(AppError::not_found("no such instance"));
  }
  if ((*gate)->owner_uid != user_of(request)) {
    co_return into_response(AppError::forbidden("not your data"));
  }
  auto loaded = co_await store::repo::character_insight::load(state.pool, *instance_id);
  if (!loaded) {
    co_return into_response(AppError::sqlx(loaded.error()));
  }
  std::optional<core::Timestamp> updated_at;
  store::repo::character_insight::CharacterInsightsRow row;
  if (*loaded) {
    row = std::move(**loaded);
    updated_at = row.updated_at;
  }
  StructWriter w;
  w.begin_object()
      .field("instance_id")
      .value(instance_id->to_string())
      .field("location")
      .value(row.location)
      .field("occupation")
      .value(row.occupation)
      .field("current_situation")
      .value(row.current_situation)
      .field("desires")
      .value(row.desires)
      .field("vulnerabilities")
      .value(row.vulnerabilities)
      .field("habits")
      .value(row.habits)
      .field("personal_values")
      .value(row.personal_values);
  write_list(w, "likes", row.likes);
  write_list(w, "dislikes", row.dislikes);
  write_list(w, "relationships", row.relationships);
  w.field("updated_at").value(instant(updated_at)).end_object();
  co_return http::json_response(200, std::move(w).text());
}

// `DELETE /comp/instance/{instance_id}/sessions`, for the owner of the instance whatever its
// status.
asio::awaitable<http::Response> archive_instance_sessions(AppState state, http::Request request) {
  const auto instance_id = http::path_uuid(request, "instance_id");
  if (!instance_id) {
    co_return http::rejection_response(instance_id.error());
  }
  const core::Uuid user_id = user_of(request);
  const auto owner = co_await persona::instance_owner(state.pool, *instance_id);
  if (!owner) {
    co_return into_response(AppError::sqlx(owner.error()));
  }
  if (!*owner) {
    co_return into_response(AppError::not_found("no such instance"));
  }
  if (**owner != user_id) {
    co_return into_response(AppError::forbidden("not your data"));
  }
  const auto archived = co_await store::repo::session_archive::archive_relationship(
      state.pool, user_id, *instance_id);
  if (!archived) {
    co_return into_response(AppError::sqlx(archived.error()));
  }
  StructWriter w;
  w.begin_object()
      .field("instance_id")
      .value(instance_id->to_string())
      .field("archived_sessions")
      .value(*archived)
      .end_object();
  co_return http::json_response(200, std::move(w).text());
}

// `POST /comp/chat/{session_id}/read`.
asio::awaitable<http::Response> mark_session_read(AppState state, http::Request request) {
  const auto session_id = http::path_uuid(request, "session_id");
  if (!session_id) {
    co_return http::rejection_response(session_id.error());
  }
  const auto session = co_await require_session_for_user(state, *session_id, user_of(request));
  if (!session) {
    co_return into_response(session.error());
  }
  const auto marked = co_await chat::mark_session_read(state.pool, *session_id);
  if (!marked) {
    co_return into_response(AppError::sqlx(marked.error()));
  }
  StructWriter w;
  w.begin_object()
      .field("session_id")
      .value(session_id->to_string())
      .field("marked")
      .value(*marked)
      .end_object();
  co_return http::json_response(200, std::move(w).text());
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
                       is_demo = dto::read_optional_bool(reader);
                       break;
                     case 3:
                       channel = dto::read_optional_string(reader);
                       break;
                     default:
                       force_new = dto::read_optional_bool(reader);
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

std::optional<std::vector<PromptTraitDto>> read_optional_prompt_traits(JsonReader& reader) {
  return dto::optional(reader, [](JsonReader& r) {
    r.begin_array("a sequence");
    std::vector<PromptTraitDto> traits;
    while (r.next_element()) {
      traits.push_back(read_prompt_trait_dto(r));
    }
    return traits;
  });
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
      user = dto::read_optional_string(reader);
    } else if (i == 1) {
      session_id = dto::read_optional_string(reader);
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

asio::awaitable<std::expected<chat::ChatSession, AppError>>
require_session_for_user(AppState state, core::Uuid session_id, core::Uuid user_id) {
  auto session = co_await chat::get_session(state.pool, session_id);
  if (!session) {
    co_return std::unexpected(AppError::sqlx(session.error()));
  }
  if (!*session) {
    co_return std::unexpected(AppError::not_found("session not found"));
  }
  if ((*session)->user_id != user_id) {
    co_return std::unexpected(AppError::forbidden("not your session"));
  }
  co_return std::move(**session);
}

void write(StructWriter& w, const ImageRequestPayloadResponse& payload) {
  w.begin_object()
      .field("message_id")
      .value(payload.message_id.to_string())
      .field("composed_prompt")
      .value(payload.composed_prompt);
  if (payload.image_ref) {
    w.field("image_ref").value(*payload.image_ref);
  }
  if (payload.aspect_ratio) {
    w.field("aspect_ratio").value(*payload.aspect_ratio);
  }
  if (payload.companion) {
    write(w.field("companion"), *payload.companion);
  }
  w.end_object();
}

asio::awaitable<std::expected<ImageRequestPayloadResponse, AppError>>
image_request_payload(AppState state, core::Uuid session_id, chat::ChatMessage msg) {
  const core::Value* image = member(metadata_of(msg), "image");
  if (image == nullptr) {
    co_return std::unexpected(AppError::not_found("not an image turn"));
  }
  const std::string* event = text_member(image, "compose_event_id");
  const auto event_id = event == nullptr ? std::nullopt : core::Uuid::parse(*event);
  if (!event_id) {
    co_return std::unexpected(
        AppError::not_found("prompt unavailable (compose event was never recorded)"));
  }
  const auto prompt = co_await store::repo::image_events::composed_prompt_in_session(
      state.pool, *event_id, session_id);
  if (!prompt) {
    co_return std::unexpected(AppError::sqlx(prompt.error()));
  }
  if (!*prompt) {
    co_return std::unexpected(AppError::not_found("prompt unavailable"));
  }
  ImageRequestPayloadResponse payload{
      .message_id = msg.id,
      .composed_prompt = core::base64::encode(**prompt, core::base64::STANDARD),
      .image_ref = owned(text_member(image, "image_ref")),
      .aspect_ratio = owned(text_member(image, "aspect_ratio")),
      .companion = std::nullopt,
  };
  if (const core::Value* companion = member(image, "companion")) {
    const auto read =
        core::json::read_content(core::json::value_text(*companion), read_image_companion);
    if (read) {
      payload.companion = *read;
    }
  }
  co_return payload;
}

void companion(http::Router& router, const AppState& state) {
  using boost::beast::http::verb;
  const auto add = [&](verb method, std::string_view path, auto handler) {
    router.add(
        method, path,
        [state, handler](http::Request request) { return handler(state, std::move(request)); },
        authenticated(state));
  };
  add(verb::post, "/comp/chat/start", start_chat);
  add(verb::get, "/comp/chat/{session_id}/history", get_history);
  add(verb::get, "/comp/chat/{session_id}/messages/{message_id}/image-request",
      get_image_request_payload);
  add(verb::get, "/comp/chat/{user_id}/sessions", list_sessions);
  add(verb::get, "/comp/user/{user_id}/profile", get_profile);
  add(verb::get, "/comp/instance/{instance_id}/profile", get_character_profile);
  add(verb::delete_, "/comp/instance/{instance_id}/sessions", archive_instance_sessions);
  add(verb::post, "/comp/chat/{session_id}/read", mark_session_read);
}

} // namespace eros::server::routes
