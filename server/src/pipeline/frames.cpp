// SPDX-License-Identifier: MIT
#include "pipeline/frames.hpp"

#include "rng.hpp"
#include "routes/views.hpp"

#include "eros/core/base64.hpp"
#include "eros/core/effects.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::pipeline {

namespace {

using core::json::StructWriter;

// A value whose serde shape core already builds, its keys in the order it was built with.
void write(StructWriter& out, const core::Json& json) {
  if (!json.is_object()) {
    out.value(core::Value(json));
    return;
  }
  out.begin_object();
  for (const auto& [key, member] : json.items()) {
    out.field(key);
    write(out, member);
  }
  out.end_object();
}

template <class T> void write_list(StructWriter& out, const std::vector<T>& items) {
  out.begin_array();
  for (const T& item : items) {
    core::Json json;
    to_json(json, item);
    write(out, json);
  }
  out.end_array();
}

std::string_view as_str(FrameActionType action) {
  switch (action) {
  case FrameActionType::Reply:
    return "reply";
  case FrameActionType::Ghost:
    return "ghost";
  case FrameActionType::ReplyImage:
    return "reply_image";
  case FrameActionType::ReplyTextImage:
    return "reply_text_image";
  case FrameActionType::ProductQa:
    return "product_qa";
  case FrameActionType::Proactive:
    return "proactive";
  }
  return "";
}

struct WriteFrame {
  StructWriter& out;

  [[nodiscard]] StructWriter& begin(std::string_view type) const {
    return out.begin_object().field("type").value(type);
  }

  void operator()(const ProtocolFrame::Meta& f) const {
    begin("meta")
        .field("message_id")
        .value(f.message_id)
        .field("action_type")
        .value(as_str(f.action_type))
        .skip_if(!f.model)
        .field("model")
        .value(f.model)
        .skip_if(!f.continues_from)
        .field("continues_from")
        .value(f.continues_from)
        .skip_if(!f.speaker_session_id)
        .field("speaker_session_id")
        .value(f.speaker_session_id ? f.speaker_session_id->to_string() : std::string{});
  }
  void operator()(const ProtocolFrame::Delta& f) const {
    begin("delta").field("message_id").value(f.message_id).field("content").value(f.content);
  }
  void operator()(const ProtocolFrame::Done& f) const {
    begin("done")
        .field("message_id")
        .value(f.message_id)
        .field("truncated")
        .value(f.truncated)
        .field("usage")
        .value(f.usage)
        .field("generation_id")
        .value(f.generation_id)
        .skip_if(!f.ghost_fallback)
        .field("ghost_fallback")
        .value(f.ghost_fallback);
  }
  void operator()(const ProtocolFrame::Final& f) const {
    begin("final").field("filtered").value(f.filtered).field("prompt_injected");
    if (f.prompt_injected) {
      out.begin_array();
      for (const std::string& tag : *f.prompt_injected) {
        out.value(tag);
      }
      out.end_array();
    } else {
      out.value(nullptr);
    }
    out.field("tier")
        .value(f.tier)
        .field("retries_chat")
        .value(f.retries_chat)
        .field("retries_filter")
        .value(f.retries_filter);
    if (!f.llm_attempts.empty()) {
      write_list(out.field("llm_attempts"), f.llm_attempts);
    }
    if (!f.gateway_errors.empty()) {
      write_list(out.field("gateway_errors"), f.gateway_errors);
    }
    if (f.activity) {
      routes::write(out.field("activity"), *f.activity);
    }
  }
  void operator()(const ProtocolFrame::Error& f) const {
    begin("error")
        .field("code")
        .value(as_str(f.code))
        .field("retryable")
        .value(f.retryable)
        .field("message")
        .value(f.message)
        .field("user_message")
        .value(f.user_message)
        .skip_if(!f.upstream_status)
        .field("upstream_status")
        .value(f.upstream_status)
        .skip_if(!f.provider_code)
        .field("provider_code")
        .value(f.provider_code);
  }
  void operator()(const ProtocolFrame::ActionResponse& f) const {
    begin("action_response")
        .field("user_message_id")
        .value(f.user_message_id.to_string())
        .field("response")
        .value(core::as_str(f.response));
  }
  void operator()(const ProtocolFrame::BodyState& f) const {
    begin("body_state").field("user_message_id").value(f.user_message_id.to_string());
    write_list(out.field("effects"), f.effects);
    core::Json needs;
    if (f.needs) {
      to_json(needs, *f.needs);
    }
    write(out.field("needs"), needs);
  }
  void operator()(const ProtocolFrame::ImageRequest& f) const {
    begin("image_request")
        .field("message_id")
        .value(f.message_id)
        .field("composed_prompt")
        .value(f.composed_prompt)
        .field("image_ref");
    core::Json image_ref;
    to_json(image_ref, f.image_ref);
    write(out, image_ref);
    out.skip_if(!f.aspect_ratio).field("aspect_ratio").value(f.aspect_ratio);
    if (f.companion) {
      routes::write(out.field("companion"), *f.companion);
    }
  }
  void operator()(const ProtocolFrame::Cast& f) const {
    begin("cast").field("speakers").begin_array();
    for (const CastEntry& speaker : f.speakers) {
      out.begin_object()
          .field("member_session_id")
          .value(speaker.member_session_id.to_string())
          .field("action_type")
          .value(as_str(speaker.action_type))
          .end_object();
    }
    out.end_array();
  }
  void operator()(const ProtocolFrame::Reasoning& f) const {
    begin("reasoning").field("content").value(f.content);
  }
  void operator()(const ProtocolFrame::SpeakerError& f) const {
    begin("speaker_error")
        .field("speaker_session_id")
        .value(f.speaker_session_id.to_string())
        .field("code")
        .value(as_str(f.code))
        .field("message")
        .value(f.message);
  }
  void operator()(const ProtocolFrame::SpeechDone& f) const {
    begin("done")
        .field("message_id")
        .value(f.message_id)
        .field("text")
        .value(f.text)
        .field("truncated")
        .value(f.truncated)
        .field("usage")
        .value(f.usage)
        .field("generation_id")
        .value(f.generation_id);
  }
  void operator()(const ProtocolFrame::ItemError& f) const {
    begin("item_error")
        .field("message_id")
        .value(f.message_id)
        .field("code")
        .value(f.code)
        .field("message")
        .value(f.message);
  }
  void operator()(const ProtocolFrame::SpeechFinal& /*f*/) const { std::ignore = begin("final"); }
  void operator()(const ProtocolFrame::Event& f) const {
    begin("event").field("event");
    if (f.event) {
      routes::write(out, *f.event);
    } else {
      out.value(nullptr);
    }
  }
  void operator()(const ProtocolFrame::Resolved& f) const {
    begin("resolved").field("status").value(f.status);
    routes::write_affinity_snapshot(out.field("affinity"), f.affinity);
    if (f.event) {
      routes::write(out.field("event"), *f.event);
    }
  }
  void operator()(const ProtocolFrame::ProactiveDone& f) const {
    begin("done")
        .field("message_id")
        .value(f.message_id)
        .field("truncated")
        .value(f.truncated)
        .field("usage")
        .value(f.usage)
        .field("generation_id")
        .value(f.generation_id)
        .field("sent_at")
        .value(core::format_rfc3339(f.sent_at))
        .field("occasion")
        .value(routes::as_str(f.occasion));
  }
};

template <class T> std::optional<core::Value> column(const std::vector<T>& failures) {
  if (failures.empty()) {
    return std::nullopt;
  }
  return core::Value(core::Json(failures));
}

} // namespace

std::string_view as_str(StreamErrorCode code) {
  switch (code) {
  case StreamErrorCode::UpstreamUnavailable:
    return "upstream_unavailable";
  case StreamErrorCode::RateLimited:
    return "rate_limited";
  case StreamErrorCode::Internal:
    return "internal";
  case StreamErrorCode::Timeout:
    return "timeout";
  case StreamErrorCode::GenerationTimeout:
    return "generation_timeout";
  case StreamErrorCode::Superseded:
    return "superseded";
  }
  return "";
}

StreamErrorCode stream_error_code_for(const llm::failure::AttemptFailure& failure) {
  if (const auto* upstream = std::get_if<llm::failure::UpstreamAttempt>(&failure.value)) {
    return upstream->http_status == 429 ? StreamErrorCode::RateLimited
                                        : StreamErrorCode::UpstreamUnavailable;
  }
  using llm::failure::GatewayKind;
  switch (std::get<llm::failure::GatewayError>(failure.value).kind) {
  case GatewayKind::OpenTimeout:
  case GatewayKind::TotalTimeout:
  case GatewayKind::IdleTimeout:
    return StreamErrorCode::Timeout;
  case GatewayKind::Config:
    return StreamErrorCode::Internal;
  case GatewayKind::Transport:
  case GatewayKind::Decode:
  case GatewayKind::ChainExhausted:
    break;
  }
  return StreamErrorCode::UpstreamUnavailable;
}

core::Uuid new_ulid() {
  // The crate draws from its own source, not from the one the turn's dice are drawn from.
  thread_local ThreadRng rng;
  const auto since_epoch = std::chrono::system_clock::now().time_since_epoch();
  const auto millis = static_cast<std::uint64_t>(std::max<std::int64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(since_epoch).count(), 0));
  const std::uint64_t high = (millis << 16U) | (rng.next_u32() & 0xFFFFU);
  const std::uint64_t low = rng.next_u64();
  std::array<std::uint8_t, 16> bytes{};
  for (std::size_t i = 0; i < 8; ++i) {
    const auto shift = static_cast<unsigned>(56 - (8 * i));
    bytes[i] = static_cast<std::uint8_t>(high >> shift);
    bytes[i + 8] = static_cast<std::uint8_t>(low >> shift);
  }
  return core::Uuid::from_bytes(bytes);
}

std::string ulid_string(const core::Uuid& id) {
  constexpr std::string_view kAlphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
  // 128 bits in 26 digits of five: the first digit holds the top three.
  std::string out;
  out.reserve(26);
  std::uint32_t buffer = 0;
  unsigned bits = 2;
  for (const std::uint8_t byte : id.as_bytes()) {
    buffer = (buffer << 8U) | byte;
    bits += 8;
    while (bits >= 5) {
      bits -= 5;
      out += kAlphabet[(buffer >> bits) & 0x1FU];
    }
  }
  return out;
}

std::string to_json_text(const ProtocolFrame& frame) {
  StructWriter out;
  std::visit(WriteFrame{out}, frame.value);
  out.end_object();
  return std::move(out).text();
}

ProtocolFrame internal_error(std::string message) {
  return ProtocolFrame::Error{
      .code = StreamErrorCode::Internal,
      .retryable = false,
      .message = std::move(message),
      .user_message = "服务出现问题，请稍后再试",
  };
}

FrameActionType frame_action_for(core::ActionType action) {
  switch (action) {
  case core::ActionType::ReplyImage:
    return FrameActionType::ReplyImage;
  case core::ActionType::ReplyTextImage:
    return FrameActionType::ReplyTextImage;
  case core::ActionType::Ghost:
    return FrameActionType::Ghost;
  case core::ActionType::ProductQa:
    return FrameActionType::ProductQa;
  default:
    return FrameActionType::Reply;
  }
}

ProtocolFrame build_image_request_frame(std::string message_id, std::string_view composed_prompt,
                                        core::ImageRef image_ref,
                                        std::optional<std::string> aspect_ratio,
                                        std::optional<routes::ImageCompanion> companion) {
  return ProtocolFrame::ImageRequest{
      .message_id = std::move(message_id),
      .composed_prompt = core::base64::encode(composed_prompt, core::base64::STANDARD),
      .image_ref = image_ref,
      .aspect_ratio = std::move(aspect_ratio),
      .companion = companion,
  };
}

std::vector<ProtocolFrame>
delegated_image_only_frames(const std::string& message_id, std::string_view composed_prompt,
                            core::ImageRef image_ref, std::optional<std::string> aspect_ratio,
                            std::optional<routes::ImageCompanion> companion) {
  return {
      ProtocolFrame::Meta{.message_id = message_id, .action_type = FrameActionType::ReplyImage},
      ProtocolFrame::Done{.message_id = message_id},
      build_image_request_frame(message_id, composed_prompt, image_ref, std::move(aspect_ratio),
                                companion),
  };
}

SplitFailures split_failures(std::span<const llm::failure::AttemptFailure> failures) {
  SplitFailures out;
  for (const llm::failure::AttemptFailure& failure : failures) {
    if (const auto* upstream = std::get_if<llm::failure::UpstreamAttempt>(&failure.value)) {
      out.llm_attempts.push_back(*upstream);
    } else {
      out.gateway_errors.push_back(std::get<llm::failure::GatewayError>(failure.value));
    }
  }
  return out;
}

std::optional<core::Value> column_of(const std::vector<llm::failure::UpstreamAttempt>& attempts) {
  return column(attempts);
}

std::optional<core::Value> column_of(const std::vector<llm::failure::GatewayError>& errors) {
  return column(errors);
}

} // namespace eros::server::pipeline
