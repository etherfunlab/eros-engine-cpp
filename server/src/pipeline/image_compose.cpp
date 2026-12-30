// SPDX-License-Identifier: MIT
#include "pipeline/image_compose.hpp"

#include "app_state.hpp"
#include "dto.hpp"
#include "log.hpp"
#include "pipeline/output_filter.hpp"
#include "pipeline/signals.hpp"
#include "prompt/prompt.hpp"
#include "timeout.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/text.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/image_events.hpp"

#include <boost/asio/awaitable.hpp>

#include <array>
#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline {

namespace asio = boost::asio;

namespace {

using core::json::JsonReader;
using llm::failure::AttemptFailure;
using llm::openrouter::ChatRequest;
using llm::openrouter::ChatResponse;
using log::kTarget;

constexpr std::string_view NONE = "（无）";

// `text` without the white space around it; empty for none.
std::string_view trimmed(const std::optional<std::string>& text) {
  return text ? core::trim(*text) : std::string_view{};
}

std::string_view or_none(std::string_view text) { return text.empty() ? NONE : text; }

std::string_view appearance_of(const core::CompanionPersona& persona) {
  const auto appearance = prompt::meta_str(persona, "appearance");
  return appearance ? core::trim(*appearance) : std::string_view{};
}

std::string wire_name(llm::model_config::StyleKey style) {
  core::Json name;
  to_json(name, style);
  return name.get<std::string>();
}

// `[label]`, the text and a blank line; nothing for a blank one.
std::string section(std::string_view label, const std::optional<std::string>& text) {
  const std::string_view body = trimmed(text);
  return body.empty() ? std::string{} : std::format("[{}]\n{}\n\n", label, body);
}

ComposeReply read_compose_reply(JsonReader& reader) {
  static constexpr std::array<std::string_view, 2> kFields{"prompt", "caption"};
  static constexpr std::array kDefaults{false, true};
  std::optional<std::string> prompt;
  std::optional<std::string> caption;
  dto::read_struct(reader, "struct ComposeReply", kFields, kDefaults, false, [&](std::size_t i) {
    if (i == 0) {
      prompt = reader.read_string();
    } else {
      caption = dto::read_optional_string(reader);
    }
  });
  if (!prompt) {
    reader.missing_field("prompt");
  }
  return {.prompt = std::move(*prompt), .caption = std::move(caption)};
}

ChatRequest request_for(const llm::model_config::ResolvedImagePromptCompose& config,
                        const std::string& model, const std::string& user_payload,
                        const std::string& task) {
  ChatRequest req;
  req.model = model;
  req.messages = {
      {.role = "system", .content = config.compose_prompt},
      {.role = "user", .content = user_payload},
  };
  req.temperature = static_cast<float>(config.temperature);
  req.max_tokens = config.max_tokens;
  req.sampling = config.sampling;
  req.task = task;
  return req;
}

} // namespace

std::string render_compose_payload(const core::CompanionPersona& persona,
                                   const ComposeSlots& slots) {
  std::string companion;
  if (slots.companion) {
    companion = std::format("[同框人物]\n{}：{}；{}\n这张图里有两个人：{} 和 {}。\n\n",
                            slots.companion->name, or_none(trimmed(slots.companion->appearance)),
                            or_none(trimmed(slots.companion->personality)),
                            slots.companion->speaker_name, slots.companion->name);
  }
  std::string intimacy{trimmed(slots.intimacy)};
  if (!intimacy.empty()) {
    intimacy += "\n\n";
  }
  // The scene and the message go in as they are, unless they are blank.
  const auto whole = [](const std::string& text) {
    return core::trim(text).empty() ? NONE : std::string_view(text);
  };
  return std::format("[人物外观]\n{}\n\n[此刻穿着]\n{}\n\n{}[身体状态]\n{}\n\n{}{}{}{}{}"
                     "[最近场景]\n{}\n\n[对方最新消息]\n{}\n\n[风格]\n{}\n\n[画幅]\n{}",
                     or_none(appearance_of(persona)), or_none(trimmed(slots.clothing)), companion,
                     or_none(trimmed(slots.body_state)), section("此刻状态", slots.current_state),
                     section("此刻所在", slots.place), section("刚才所在", slots.last_place),
                     section("对方", slots.partner_gender), intimacy, whole(slots.recent_scene),
                     whole(slots.latest_user_msg), wire_name(slots.style),
                     slots.aspect_ratio ? std::string_view(*slots.aspect_ratio) : "（未指定）");
}

core::Value compose_inputs_json(const core::CompanionPersona& persona, const ComposeSlots& slots) {
  core::Value out = core::Value::object();
  out["appearance"] = appearance_of(persona);
  out["clothing"] = trimmed(slots.clothing);
  out["body_state"] = trimmed(slots.body_state);
  out["current_state"] = trimmed(slots.current_state);
  out["place"] = trimmed(slots.place);
  out["last_place"] = trimmed(slots.last_place);
  out["partner_gender"] = trimmed(slots.partner_gender);
  out["intimacy"] = trimmed(slots.intimacy);
  out["recent_scene"] = core::trim(slots.recent_scene);
  out["latest_user_msg"] = core::trim(slots.latest_user_msg);
  out["style"] = wire_name(slots.style);
  out["aspect_ratio"] = slots.aspect_ratio.value_or("");
  if (slots.companion) {
    core::Value& companion = out["companion"] = core::Value::object();
    companion["name"] = slots.companion->name;
    companion["appearance"] = trimmed(slots.companion->appearance);
    companion["personality"] = trimmed(slots.companion->personality);
  }
  return out;
}

ComposeReply parse_compose_reply(std::string_view raw) {
  const std::optional<ComposeReply> read = parse_llm_json(raw, read_compose_reply);
  if (!read) {
    return {.prompt = std::string(core::trim(raw)), .caption = std::nullopt};
  }
  ComposeReply out{.prompt = std::string(core::trim(read->prompt)), .caption = std::nullopt};
  if (const std::string_view caption = trimmed(read->caption); !caption.empty()) {
    out.caption = std::string(caption);
  }
  return out;
}

asio::awaitable<ComposeRun>
run_image_prompt_compose(AppState state, std::optional<core::Uuid> session_id,
                         llm::model_config::ResolvedImagePromptCompose config,
                         std::string user_payload, std::string task) {
  std::vector<std::string> chain{config.model};
  chain.insert(chain.end(), config.fallback_model.begin(), config.fallback_model.end());
  ComposeRun out;
  for (const std::string& model : chain) {
    ++out.attempts;
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto called = co_await timeout<std::expected<ChatResponse, llm::LlmError>>(
        FILTER_TIMEOUT, state.openrouter->execute(request_for(config, model, user_payload, task)));
    if (!called || !*called) {
      if (!called) {
        log::warn(kTarget, std::format("image-compose: timeout; next model={}", model));
        out.failures.push_back(filter_timeout_failure(task, model));
      } else {
        const llm::LlmError& error = called->error();
        log::warn(kTarget, std::format("image-compose: model error; next model={} error={}", model,
                                       to_string(error)));
        out.failures.push_back(AttemptFailure::from_llm_error(task, model, error));
      }
      out.last_failure = operation_failure_pointer(out.failures);
      // An earlier model's answer does not describe a chain that ended without one.
      out.last_generation_id.reset();
      continue;
    }
    const ChatResponse& response = **called;
    std::optional<std::string> generation_id =
        co_await record_generation(state.pool, GenerationRecord{
                                                   .task = task,
                                                   .session_id = session_id,
                                                   .generation_id = response.generation_id,
                                                   .model = response.model,
                                                   .served_model = response.model,
                                                   .usage = response.usage,
                                               });
    const std::string_view text = core::trim(response.reply);
    ComposeReply reply = parse_compose_reply(text);
    if (reply.prompt.empty()) {
      if (text.empty()) {
        log::warn(kTarget, std::format("image-compose: empty reply; next model={}", model));
        out.last_failure = "empty";
      } else {
        log::warn(kTarget,
                  std::format("image-compose: empty prompt after parse; next model={}", model));
        out.last_failure = "empty_prompt";
      }
      out.last_generation_id = std::move(generation_id);
      continue;
    }
    out.outcome = ComposeOutcome{
        .prompt = std::move(reply.prompt),
        .caption = std::move(reply.caption),
        .model = response.model.value_or(model),
        .generation_id = std::move(generation_id),
        .variant = config.variant_key,
    };
    out.last_failure.reset();
    out.last_generation_id.reset();
    break;
  }
  co_return out;
}

asio::awaitable<std::optional<core::Uuid>>
record_compose_event(store::Pool pool, store::repo::image_events::ImageComposeEventInsert event) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto recorded = co_await timeout(
      AUDIT_WRITE_TIMEOUT, store::repo::image_events::record(std::move(pool), std::move(event)));
  if (!recorded) {
    log::warn(kTarget, "chat_images_events: audit write timed out");
    co_return std::nullopt;
  }
  if (!*recorded) {
    log::warn(kTarget, std::format("chat_images_events: audit write failed error={}",
                                   store::to_string(recorded->error())));
    co_return std::nullopt;
  }
  co_return **recorded;
}

std::string compose_image_prompt(llm::model_config::StyleKey style,
                                 const core::CompanionPersona& persona, std::string_view subject) {
  std::string out{llm::model_config::style_preset(style)};
  for (const std::string_view part : {appearance_of(persona), core::trim(subject)}) {
    if (!part.empty()) {
      out += '\n';
      out += part;
    }
  }
  return out;
}

core::Value build_delegated_image_marker(const DelegatedImageMarker& marker) {
  core::Value out = core::Value::object();
  out["prompt"] = marker.subject;
  core::Json image_ref;
  to_json(image_ref, marker.image_ref);
  out["image_ref"] = core::Value(image_ref);
  if (marker.companion) {
    core::Value& companion = out["companion"] = core::Value::object();
    companion["member_session_id"] = marker.companion->member_session_id.to_string();
    companion["instance_id"] = marker.companion->instance_id.to_string();
  }
  if (const std::string caption = marker.caption.value_or(""); !core::trim(caption).empty()) {
    out["caption"] = caption;
  }
  const auto put = [&out](const char* key, const std::optional<std::string>& text) {
    if (text && !text->empty()) {
      out[key] = *text;
    }
  };
  put("aspect_ratio", marker.aspect_ratio);
  put("compose_variant", marker.compose_variant);
  put("compose_model", marker.compose_model);
  put("compose_generation_id", marker.compose_generation_id);
  if (marker.compose_event_id) {
    out["compose_event_id"] = marker.compose_event_id->to_string();
  }
  if (marker.edit_of) {
    out["edit_of"] = marker.edit_of->to_string();
  }
  return out;
}

} // namespace eros::server::pipeline
