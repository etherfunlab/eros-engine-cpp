// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `build_delegated_image_prompt` (`pipeline/stream.rs`): the prompt of a picture, from
// what the turn knows, with its audit row and her outfit on the scene state. Chat turns, group
// turns and life events share it.

#include "abort_on_drop.hpp"
#include "app_state.hpp"
#include "pipeline/image_compose.hpp"
#include "pipeline/turn.hpp"
#include "routes/companion_stream.hpp"
#include "routes/views.hpp"

#include "eros/core/persona.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::pipeline {

// The style and the aspect ratio of a picture.
struct ImageTurnInputs {
  llm::model_config::StyleKey style = llm::model_config::StyleKey::Realistic;
  std::optional<std::string> aspect_ratio;
};

// The request's style, else the default one; the plan's aspect ratio, else the request's, a blank
// one counting as none.
ImageTurnInputs resolve_image_turn_inputs(const core::ActionPlan& plan,
                                          const std::optional<routes::ImageReplyParams>& image);

// `source` of the picture of a life event's message.
inline constexpr std::string_view EVENT_SOURCE = "event";

// `source` of a chat or group turn's picture. An action that sends no picture is warned.
std::string_view compose_source(core::ActionType action);

// What a picture is asked for with.
struct PictureAsk {
  core::CompanionPersona persona;
  core::ActionPlan plan;
  // The request's image parameters.
  std::optional<routes::ImageReplyParams> image;
  // The conversation as a picture reads it, an earlier picture of hers without its caption.
  std::string scene;
  core::Uuid user_id;
  // The session the picture is recorded under.
  core::Uuid session_id;
  // `compose_source(plan.action_type)`, or `EVENT_SOURCE`.
  std::string_view source;
  turn::TurnFacts facts;
  // The second person of a group's picture.
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTNEXTLINE(readability-redundant-member-init)
  std::optional<ImageCompanionContext> companion = {};
};

// The prompt of a picture and what its marker says of it.
struct DelegatedImagePrompt {
  // What the composer said the picture shows; empty without an outcome, when the prompt is a plain
  // portrait of her.
  std::string subject;
  std::optional<std::string> caption;
  std::optional<std::string> aspect_ratio;
  // The whole prompt, for the `image_request` frame.
  std::string composed_prompt;
  // Of the composer's outcome.
  std::optional<std::string> compose_variant;
  std::optional<std::string> compose_model;
  std::optional<std::string> compose_generation_id;
  // The audit row; none when it was not stored.
  std::optional<core::Uuid> compose_event_id;
  // The wardrobe steward's failed attempts, then the composer's, for the `final` frame.
  std::vector<llm::failure::AttemptFailure> failures;

  // What `build_delegated_image_marker` writes of it.
  [[nodiscard]] DelegatedImageMarker
  marker(core::ImageRef image_ref,
         std::optional<routes::ImageCompanion> companion = std::nullopt) const;
};

// Dresses her, asks the composer what the picture shows, and writes the audit row and then her
// outfit. The steward is asked when nothing else dresses her, before the composer's model is
// chosen; each choice of a model advances its task's cursor. Fails open: without an answer the
// prompt is a plain portrait. A cancelled caller throws `operation_aborted`, and what is not
// written yet is not written. Runs on a strand.
boost::asio::awaitable<DelegatedImagePrompt> build_delegated_image_prompt(AppState state,
                                                                          PictureAsk ask);

// The picture `early`, started beside her words, once they are out. One whose task threw is built
// again from `ask`, as when a task of upstream's panics. `early` is the caller's own.
boost::asio::awaitable<DelegatedImagePrompt> join_picture(AbortOnDrop<DelegatedImagePrompt>* early,
                                                          AppState state, PictureAsk ask);

} // namespace eros::server::pipeline
