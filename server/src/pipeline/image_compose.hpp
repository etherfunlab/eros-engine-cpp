// SPDX-License-Identifier: MIT
#pragma once

// Upstream's picture composer (`pipeline/stream.rs`): a model that writes what a picture shows from
// what the turn knows. The engine draws nothing itself: the prompt built here goes to the client in
// an `image_request` frame, and `metadata.image` of the reply says what was asked for.

#include "app_state.hpp"
#include "routes/views.hpp"

#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/image_events.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::pipeline {

// `ImageCompanionContext`: what the composer hears of the second person in a group picture.
struct ImageCompanionContext {
  std::string name;
  std::optional<std::string> appearance;
  std::optional<std::string> personality;
  // Whose picture it is.
  std::string speaker_name;
};

// What a picture is composed from, besides the persona's appearance: the payload the model reads
// and the `inputs` of the audit row are both built from it. Upstream passes each as an argument.
struct ComposeSlots {
  std::string recent_scene;
  std::string latest_user_msg;
  llm::model_config::StyleKey style = llm::model_config::StyleKey::Realistic;
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::optional<std::string> aspect_ratio = {};
  std::optional<std::string> clothing = {};
  std::optional<std::string> body_state = {};
  // What she is doing.
  std::optional<std::string> current_state = {};
  std::optional<std::string> place = {};
  // Where she was a short while ago.
  std::optional<std::string> last_place = {};
  std::optional<std::string> partner_gender = {};
  // A whole section, its label included.
  std::optional<std::string> intimacy = {};
  std::optional<ImageCompanionContext> companion = {};
  // NOLINTEND(readability-redundant-member-init)
};

// How she looks, as her card has it, trimmed; empty without one. The view is into `persona`.
std::string_view appearance_of(const core::CompanionPersona& persona);

// The name a request gives the style.
std::string wire_name(llm::model_config::StyleKey style);

// `render_compose_payload[_with]`: the composer's user message. A slot every picture has says
// `（无）` when it is blank, and the aspect ratio `（未指定）` when there is none; the section of
// any other blank slot is left out.
std::string render_compose_payload(const core::CompanionPersona& persona,
                                   const ComposeSlots& slots);

// `compose_inputs_json[_with]`: the slots as the audit row's `inputs` holds them, an absent one as
// the empty string; `companion` only when there is one.
core::Value compose_inputs_json(const core::CompanionPersona& persona, const ComposeSlots& slots);

// What the composer wrote: what the picture shows, and a short line about it for the chat history.
struct ComposeReply {
  std::string prompt;
  std::optional<std::string> caption;

  bool operator==(const ComposeReply&) const = default;
};

// `parse_compose_reply`: `{"prompt", "caption"?}`, whole or inside fences or prose. An answer that
// is neither is the prompt itself, with no caption. Both are trimmed, and a blank caption is none.
ComposeReply parse_compose_reply(std::string_view raw);

// `ComposeOutcome`: an answer that can be used.
struct ComposeOutcome {
  std::string prompt;
  std::optional<std::string> caption;
  // The model the provider named, else the one asked.
  std::string model;
  // Set only when the generation's row was stored.
  std::optional<std::string> generation_id;
  // Which of the configured prompts was used.
  std::optional<std::string> variant;
};

// `ComposeRun`: how a walk of the composer's chain ended. Without an outcome it is `exhausted`.
struct ComposeRun {
  std::optional<ComposeOutcome> outcome;
  // How many models were asked.
  std::int16_t attempts = 0;
  // Why there is no outcome: the last model answered nothing (`empty`) or an empty prompt
  // (`empty_prompt`), or failed, which names the column `failures` points at (`upstream_error` or
  // `gateway_error`). None with an outcome.
  std::optional<std::string> last_failure;
  // The generation of the last model's answer, when it did answer and there is no outcome.
  std::optional<std::string> last_generation_id;
  // Every call that failed, those before an outcome too. An answer that could not be used is none.
  std::vector<llm::failure::AttemptFailure> failures;
};

// `run_image_prompt_compose`: asks each model of `config`'s chain in turn, for `FILTER_TIMEOUT` at
// the most, until one writes a prompt. `task` names the call: `chat_image_prompt_compose` or
// `chat_image_edit_compose`. A cancelled call throws `operation_aborted`. Runs on a strand.
boost::asio::awaitable<ComposeRun>
run_image_prompt_compose(AppState state, std::optional<core::Uuid> session_id,
                         llm::model_config::ResolvedImagePromptCompose config,
                         std::string user_payload, std::string task);

// `record_compose_event`: stores the audit row, waiting at most two seconds. Its id; none when it
// was not stored, which is logged and never fails the caller. A cancelled call throws
// `operation_aborted`. Runs on a strand.
boost::asio::awaitable<std::optional<core::Uuid>>
record_compose_event(store::Pool pool, store::repo::image_events::ImageComposeEventInsert event);

// `compose_image_prompt` (`pipeline/handlers.rs`): the prompt a picture is drawn from: the style's
// preset, her appearance and the subject, a line each, a blank one left out.
std::string compose_image_prompt(llm::model_config::StyleKey style,
                                 const core::CompanionPersona& persona, std::string_view subject);

// What `metadata.image` says of a picture that was asked for.
struct DelegatedImageMarker {
  // What the composer said the picture shows, not the whole prompt. Empty without an outcome.
  std::string subject;
  core::ImageRef image_ref = core::ImageRef::Face;
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::optional<std::string> caption = {};
  std::optional<std::string> aspect_ratio = {};
  // Of the composer's outcome.
  std::optional<std::string> compose_variant = {};
  std::optional<std::string> compose_model = {};
  std::optional<std::string> compose_generation_id = {};
  // What `record_compose_event` returned.
  std::optional<core::Uuid> compose_event_id = {};
  // The message this picture is a revision of. Image edits only.
  std::optional<core::Uuid> edit_of = {};
  std::optional<routes::ImageCompanion> companion = {};
  // NOLINTEND(readability-redundant-member-init)
};

// `build_delegated_image_marker[_with]`: `prompt` and `image_ref`, and a key for each other member
// that is there; a blank caption and any other empty text are not.
core::Value build_delegated_image_marker(const DelegatedImageMarker& marker);

} // namespace eros::server::pipeline
