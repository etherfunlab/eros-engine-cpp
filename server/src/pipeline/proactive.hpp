// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/proactive.rs`: a message the persona starts, a greeting, an opener, a life
// event, a life choice's words or the cold war's. The caller decides whether she speaks; this
// generates the message and stores it, with no user row, no judge and no post-processing.
//
// A greeting, an opener, an answer's words and the cold war's yield to any message that landed at
// or after `since`. An event is stamped when its message is written and yields only to an event
// under way that it must wait for, or to one with its key; an ask yields to a pending choice.

#include "app_state.hpp"
#include "error.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/proactive_cue.hpp"
#include "prompt/prompt.hpp"
#include "rng.hpp"

#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <string>
#include <vector>

namespace eros::server::pipeline::proactive {

// One message to generate.
struct Greeting {
  core::Uuid session_id;
  core::Uuid user_id;
  core::Uuid instance_id;
  core::CompanionPersona persona;
  prompt::NowContext now;
  Occasion occasion;
  // What her memories are searched with: the holidays' names, `生日` for a birthday, or the latest
  // user row's text.
  std::string recall_query;
  // The insert's cutoff: no message but a dated greeting may have landed at or after it. The local
  // midnight for a holiday (the user's clock) or a birthday (hers), the request's start for the
  // others. An event does not read it.
  core::Timestamp since;
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::optional<std::string> tier = {};
  std::vector<core::PromptTrait> prompt_traits = {};
  core::MemoryScope memory_scope = core::MemoryScope_default();
  core::AffinityScope affinity_scope = core::AffinityScope::bond();
  std::optional<core::LlmAudit> audit = {};
  // The caller's own keys of the row's metadata, an object: the raw locale.
  core::Value metadata = core::Value::object();
  // The id a streamed message is stored under, when the caller has already told the client;
  // `greet_stream` makes one otherwise, and `greet` always does.
  std::optional<core::Uuid> message_id = {};
  // NOLINTEND(readability-redundant-member-init)
};

// Generates and stores the message. None when the model's reply was blank, and when the insert
// yielded; but a dated greeting or an opener that yielded to another call's for the same local date
// or `open_key` gives that call's row. For an event the caller reads the event by its key.
//
// `rng` is drawn from once at a fixed moment of the `erotic` tone whose gate is open, then once for
// a picture. A cancelled caller throws `operation_aborted`. Runs on a strand.
boost::asio::awaitable<std::expected<std::optional<store::repo::chat::ChatMessage>, AppError>>
greet(AppState state, Greeting greeting, Rng* rng);

// `greet` as frames: `meta`, a `delta` for each piece, `done`, an `image_request` for an event with
// a picture, `final`; `final` alone for a blank reply; an `error` as the last frame when no model
// served, one failed after some of her text was sent, or the insert yielded (`superseded`). The row
// is stored before `done`, under the id `meta` announced.
//
// `fixed_retryable` is the `retryable` of every `error` but `superseded`'s, for a caller whose
// request cannot be made again. Otherwise as `greet`.
boost::asio::awaitable<void> greet_stream(AppState state, Greeting greeting,
                                          std::optional<bool> fixed_retryable, FrameSink sink,
                                          Rng* rng);

// The frames of a stored message, for a repeated key: `meta`, all its text as one `delta`, `done`,
// `image_request` when given, `final`.
std::vector<ProtocolFrame> replay_frames(const store::repo::chat::ChatMessage& message,
                                         std::optional<ProtocolFrame> image_request = std::nullopt);

// The `final` of a stream that generated nothing and replays nothing.
ProtocolFrame bare_final(std::optional<std::string> tier);

} // namespace eros::server::pipeline::proactive
