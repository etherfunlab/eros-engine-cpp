// SPDX-License-Identifier: MIT
#pragma once

// The wire frames of a streamed turn (upstream's `ProtocolFrame`, `pipeline/stream.rs`), their
// JSON, and the message ids they carry. The frames that a user action's picture, the judge's
// reasoning, a group or a proactive message send are stage 5's.

#include "eros/core/effects.hpp"
#include "eros/core/json.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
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
};

// `action_type` of a `meta` frame. A plain-text turn is `reply`.
enum class FrameActionType : std::uint8_t { Reply, Ghost, ProductQa };

struct ProtocolFrame {
  struct Meta {
    std::string message_id;
    FrameActionType action_type = FrameActionType::Reply;
    std::optional<std::string> model = std::nullopt;
    std::optional<std::string> continues_from = std::nullopt;
    // Set on a replayed group turn's rows only.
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
  // Its `needs` is `null`: only the judge rates them.
  struct BodyState {
    core::Uuid user_message_id;
    std::vector<core::ActiveEffect> effects;

    bool operator==(const BodyState&) const = default;
  };

  // A frame is any one of them. NOLINTNEXTLINE(google-explicit-constructor)
  template <class Frame> ProtocolFrame(Frame frame) : value(std::move(frame)) {}

  std::variant<Meta, Delta, Done, Final, Error, ActionResponse, BodyState> value;

  bool operator==(const ProtocolFrame&) const = default;
};

// Where a turn's frames go, in order.
using FrameSink = std::function<void(ProtocolFrame)>;

// `serde_json::to_string(&frame)`.
std::string to_json_text(const ProtocolFrame& frame);

// The frame of a turn that broke inside the engine: not retryable, `服务出现问题，请稍后再试`.
ProtocolFrame internal_error(std::string message);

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
