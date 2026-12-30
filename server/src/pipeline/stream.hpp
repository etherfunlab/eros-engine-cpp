// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `run_stream_with` and `replay_stream` (`pipeline/stream.rs`) for a 1:1 turn: what the
// turn reads, what is decided, the reply streamed, and what it leaves stored. The rules on its
// action are in turn_rules.hpp, the judge and the plan in turn_plan.hpp, a product answer in
// product_answer.hpp, and what the reply is built from in reply_facts.hpp.

#include "app_state.hpp"
#include "byok.hpp"
#include "pipeline/frames.hpp"
#include "prompt/holiday.hpp"
#include "rng.hpp"
#include "routes/companion_stream.hpp"
#include "routes/user_gender.hpp"

#include "eros/core/effects.hpp"
#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace eros::server::pipeline {

// `PersistedUserMessage`: the stored user message a turn answers, and what its request asked for.
struct PersistedUserMessage {
  core::Uuid user_message_id;
  core::Uuid session_id;
  core::Uuid user_id;
  core::Uuid instance_id;
  std::string content;
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::vector<core::PromptTrait> prompt_traits = {};
  std::optional<core::LlmAudit> audit = {};
  std::optional<std::string> tier = {};
  core::MemoryScope memory_scope = core::MemoryScope_default();
  core::AffinityScope affinity_scope = {};
  std::optional<core::QuotedMessage> quote = {};
  // What the user did besides talking, and the `fkk` on it.
  std::optional<core::UserAction> action = {};
  bool fkk = false;
  // The outfit the caller named for the turn.
  std::optional<std::string> outfit = {};
  // The picture the user sent.
  std::optional<std::string> image_url = {};
  // The request's `image` block: its caller takes a picture this turn.
  std::optional<routes::ImageReplyParams> image = {};
  holiday::UserLocale user_locale = {};
  std::optional<routes::UserGender> user_gender = {};
  // NOLINTEND(readability-redundant-member-init)

  // Whether the caller asks for a picture whatever is decided.
  [[nodiscard]] bool force_image() const { return image && image->force; }

  // `to_event`: the turn as the decision and the post-processing see it.
  [[nodiscard]] core::Event to_event() const;
};

struct TurnInputs {
  PersistedUserMessage message;
  core::CompanionPersona persona;
  // The user's own provider for the turn's reply; null when the platform's models answer it.
  std::shared_ptr<const byok::ByokTurn> byok = nullptr;
};

// Runs the turn, its frames to `sink` in order, and hands a reply to post-processing. Returns once
// the turn is over, answered or not; it ends on `final`, or on `error` when it broke. `rng` is
// upstream's `thread_rng`; it must outlive the turn. Runs on a strand.
boost::asio::awaitable<void> run_stream_with(AppState state, TurnInputs in, FrameSink sink,
                                             Rng* rng);

// `replay_stream`: the frames of a turn already answered, from its stored rows; `ghost` for one
// that was met with silence.
void replay_stream(const AppState& state, bool ghost,
                   const std::vector<store::repo::chat::ReplayMessage>& rows,
                   const FrameSink& sink);

// `body_state_frame`: the turn's lingering effects and her needs; none when there is neither.
std::optional<ProtocolFrame> body_state_frame(core::Uuid user_message_id,
                                              const std::vector<core::ActiveEffect>& effects,
                                              const std::optional<core::Needs>& needs);

// `action_response_frame`: the response stored with a user row's action; none without one.
std::optional<ProtocolFrame> action_response_frame(core::Uuid user_message_id,
                                                   const core::Value* metadata);

} // namespace eros::server::pipeline
