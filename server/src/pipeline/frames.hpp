// SPDX-License-Identifier: MIT
#pragma once

// The wire frames of a streamed turn and of a message she sends on her own (upstream's
// `ProtocolFrame`, `pipeline/stream.rs`), their JSON, and the message ids they carry.

#include "routes/views.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/effects.hpp"
#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::pipeline {

// `Ulid::new`: a message id, 48 bits of milliseconds since the epoch and 80 random bits, as the
// UUID of the same bits.
core::Uuid new_ulid();

// A message id on the wire: its 26 Crockford base-32 digits.
std::string ulid_string(const core::Uuid& id);

enum class StreamErrorCode : std::uint8_t {
  UpstreamUnavailable,
  RateLimited,
  Internal,
  Timeout,
  // The whole generation outlived its limit.
  GenerationTimeout,
  // A message she sent on her own came after a newer one and was not stored.
  Superseded,
};

// The code on the wire.
std::string_view as_str(StreamErrorCode code);

// `stream_error_code_for`: the code of an `error` frame that a failed call ends in.
StreamErrorCode stream_error_code_for(const llm::failure::AttemptFailure& failure);

// `action_type` of a `meta` frame and of a `cast` entry. A plain-text turn is `reply`: the wire has
// no `reply_text`, though it has `reply_text_image`.
// `proactive` is a message she sends on her own.
enum class FrameActionType : std::uint8_t {
  Reply,
  Ghost,
  ReplyImage,
  ReplyTextImage,
  ProductQa,
  Proactive,
};

// `frame_action_for`: what the wire calls the action a turn was planned with.
FrameActionType frame_action_for(core::ActionType action);

// One speaker of a `cast` frame.
struct CastEntry {
  core::Uuid member_session_id;
  FrameActionType action_type = FrameActionType::Reply;

  bool operator==(const CastEntry&) const = default;
};

struct ProtocolFrame {
  struct Meta {
    std::string message_id;
    FrameActionType action_type = FrameActionType::Reply;
    std::optional<std::string> model = std::nullopt;
    std::optional<std::string> continues_from = std::nullopt;
    // The group member who speaks this message; none on a 1:1 turn.
    std::optional<core::Uuid> speaker_session_id = std::nullopt;

    bool operator==(const Meta&) const = default;
  };
  struct Delta {
    std::string message_id;
    std::string content;

    bool operator==(const Delta&) const = default;
  };
  struct Done {
    std::string message_id;
    bool truncated = false;
    // The provider's usage without the hidden keys.
    std::optional<core::Value> usage = std::nullopt;
    std::optional<std::string> generation_id = std::nullopt;
    // The served reply came out empty and stands as a silence.
    bool ghost_fallback = false;

    bool operator==(const Done&) const = default;
  };
  struct Final {
    bool filtered = false;
    std::optional<std::vector<std::string>> prompt_injected = std::nullopt;
    std::optional<std::string> tier = std::nullopt;
    std::uint32_t retries_chat = 0;
    std::uint32_t retries_filter = 0;
    // GCC warns of a member left out of a designated initialiser unless it has one of its own.
    // NOLINTBEGIN(readability-redundant-member-init)
    std::vector<llm::failure::UpstreamAttempt> llm_attempts = {};
    std::vector<llm::failure::GatewayError> gateway_errors = {};
    // The date an accepted invitation opened on this turn.
    std::optional<routes::ActivityView> activity = {};
    // NOLINTEND(readability-redundant-member-init)

    bool operator==(const Final&) const = default;
  };
  struct Error {
    StreamErrorCode code = StreamErrorCode::Internal;
    bool retryable = false;
    std::string message;
    std::string user_message;
    std::optional<std::uint16_t> upstream_status = std::nullopt;
    std::optional<std::string> provider_code = std::nullopt;

    bool operator==(const Error&) const = default;
  };
  struct ActionResponse {
    core::Uuid user_message_id;
    core::ActionResponse response = core::ActionResponse::Accept;

    bool operator==(const ActionResponse&) const = default;
  };
  struct BodyState {
    core::Uuid user_message_id;
    std::vector<core::ActiveEffect> effects;
    std::optional<core::Needs> needs = std::nullopt;

    bool operator==(const BodyState&) const = default;
  };
  // A picture the client is to draw: the engine draws none itself.
  struct ImageRequest {
    std::string message_id;
    // The whole prompt in padded standard base64.
    std::string composed_prompt;
    core::ImageRef image_ref = core::ImageRef::Face;
    std::optional<std::string> aspect_ratio = std::nullopt;
    // The second person in the picture, on a group turn that seated one.
    std::optional<routes::ImageCompanion> companion = std::nullopt;

    bool operator==(const ImageRequest&) const = default;
  };
  // Who is about to speak in a group turn, in order.
  struct Cast {
    std::vector<CastEntry> speakers;

    bool operator==(const Cast&) const = default;
  };
  // A piece of the judge's reasoning, or of the group director's.
  struct Reasoning {
    std::string content;

    bool operator==(const Reasoning&) const = default;
  };
  // One speaker of a group turn failed. The turn goes on with the next.
  struct SpeakerError {
    core::Uuid speaker_session_id;
    StreamErrorCode code = StreamErrorCode::Internal;
    std::string message;

    bool operator==(const SpeakerError&) const = default;
  };
  // The end of one item of a speech-markup request, sent as `done`: its whole text.
  struct SpeechDone {
    std::string message_id;
    std::string text;
    bool truncated = false;
    std::optional<core::Value> usage = std::nullopt;
    std::optional<std::string> generation_id = std::nullopt;
    // The model that served. For the route's JSON response: the frame leaves it out.
    std::optional<std::string> model = std::nullopt;

    bool operator==(const SpeechDone&) const = default;
  };
  // One item of a speech-markup request failed. The stream goes on.
  struct ItemError {
    std::string message_id;
    std::string code;
    std::string message;

    bool operator==(const ItemError&) const = default;
  };
  // The end of a speech-markup stream, sent as `final` with nothing in it.
  struct SpeechFinal {
    bool operator==(const SpeechFinal&) const = default;
  };
  // The first frame of an events request: the event drawn, `null` when none was. One with a
  // `message_id` is not stored yet and stands once that message's `done` arrives.
  struct Event {
    std::optional<routes::EventView> event;

    bool operator==(const Event&) const = default;
  };
  // The first frame of an answered life choice: the committed answer.
  struct Resolved {
    std::string status;
    // With its decay applied and its endpoints refreshed.
    core::Affinity affinity;
    std::optional<routes::EventView> event = std::nullopt;

    bool operator==(const Resolved&) const = default;
  };
  // The end of a message she sends on her own, sent as `done`: with when its row was stored and
  // why she spoke.
  struct ProactiveDone {
    std::string message_id;
    bool truncated = false;
    std::optional<core::Value> usage = std::nullopt;
    std::optional<std::string> generation_id = std::nullopt;
    core::Timestamp sent_at;
    routes::GreetingOccasion occasion = routes::GreetingOccasion::Holiday;

    bool operator==(const ProactiveDone&) const = default;
  };

  // A frame is any one of them. NOLINTNEXTLINE(google-explicit-constructor)
  template <class Frame> ProtocolFrame(Frame frame) : value(std::move(frame)) {}

  std::variant<Meta, Delta, Done, Final, Error, ActionResponse, BodyState, ImageRequest, Cast,
               Reasoning, SpeakerError, SpeechDone, ItemError, SpeechFinal, Event, Resolved,
               ProactiveDone>
      value;

  bool operator==(const ProtocolFrame&) const = default;
};

// Where a turn's frames go, in order.
using FrameSink = std::function<void(ProtocolFrame)>;

// `serde_json::to_string(&frame)`.
std::string to_json_text(const ProtocolFrame& frame);

// The frame of a turn that broke inside the engine: not retryable, `服务出现问题，请稍后再试`.
ProtocolFrame internal_error(std::string message);

// `build_image_request_frame[_with]`: the `image_request` frame of `composed_prompt`, which it
// encodes.
ProtocolFrame
build_image_request_frame(std::string message_id, std::string_view composed_prompt,
                          core::ImageRef image_ref, std::optional<std::string> aspect_ratio,
                          std::optional<routes::ImageCompanion> companion = std::nullopt);

// `delegated_image_only_frames[_with]`: the three frames of a turn that answers with a picture
// alone: `meta`, `done`, `image_request`. A group turn sets the `meta`'s speaker afterwards.
std::vector<ProtocolFrame>
delegated_image_only_frames(const std::string& message_id, std::string_view composed_prompt,
                            core::ImageRef image_ref, std::optional<std::string> aspect_ratio,
                            std::optional<routes::ImageCompanion> companion = std::nullopt);

// The failures of a turn by the column that owns them, each in the order they came.
struct SplitFailures {
  std::vector<llm::failure::UpstreamAttempt> llm_attempts;
  std::vector<llm::failure::GatewayError> gateway_errors;
};
SplitFailures split_failures(std::span<const llm::failure::AttemptFailure> failures);

// The JSON of a failure list as its column stores it; none for an empty one.
std::optional<core::Value> column_of(const std::vector<llm::failure::UpstreamAttempt>& attempts);
std::optional<core::Value> column_of(const std::vector<llm::failure::GatewayError>& errors);

} // namespace eros::server::pipeline
