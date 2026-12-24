// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/post_process.rs`: what runs once a turn has been answered. The turn spawns
// it and does not wait for it.

#include "app_state.hpp"
#include "pipeline/turn.hpp"

#include "eros/core/persona.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/scene_state.hpp"

#include <boost/asio/any_io_executor.hpp>

#include <optional>
#include <string>
#include <vector>

namespace eros::server::pipeline {

// `ProducedMessage`: an assistant message the turn stored, and its text.
struct ProducedMessage {
  core::Uuid message_id;
  std::string full_text;
  core::ActionType action = core::ActionType::ReplyText;

  bool operator==(const ProducedMessage&) const = default;
};

// `SecretaryTurn`: what the scene secretary reads of the turn. Its `scene` is the scene director's,
// which is stage 5's.
struct SecretaryTurn {
  std::optional<turn::UserImage> user_image;
  // Where she was before the turn.
  std::optional<store::repo::scene_state::StoredPlace> stored_place;
  bool romance_compatible = false;
};

// `ReactionTurn`: its presence says the turn is a 1:1 chat turn.
struct ReactionTurn {
  std::optional<turn::UserImage> user_image;
};

// `run_with`'s arguments, under upstream's names, without `user_locale`: resolving a user's locale
// is stage 5's, and a turn without one hands on an empty one.
struct PostProcessInputs {
  AppState state;
  core::Uuid session_id;
  core::Uuid user_id;
  core::Uuid instance_id;
  core::CompanionPersona persona;
  core::Event event;
  core::ActionPlan plan;
  std::vector<ProducedMessage> produced;
  // None on a date.
  std::optional<SecretaryTurn> secretary;
  std::optional<ReactionTurn> reaction;
};

// Starts the turn's post-processing on the context of `executor` and returns at once.
void spawn_post_process(const boost::asio::any_io_executor& executor, PostProcessInputs inputs);

} // namespace eros::server::pipeline
