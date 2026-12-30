// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/post_process.rs`: what runs once a turn has been answered. The turn spawns
// it and does not wait for it.

#include "app_state.hpp"
#include "pipeline/turn.hpp"

#include "eros/core/affinity_fwd.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/scene_state.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

#include <optional>
#include <span>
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

// `SecretaryTurn`: what the scene secretary reads of the turn.
struct SecretaryTurn {
  // The scene director's scene for the turn, none when it is off or gave none.
  std::optional<std::string> scene = std::nullopt;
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

// The lines a refused action drops by one tier; none on any other turn, for an action her world
// rules out, and for a refusal the plan marks free.
std::span<const core::AffinityLine>
tier_drop_for(const core::Event& event, const core::ActionPlan& plan, const core::Worlds& setting);

// `reaction_due`: whether a uniform `draw` in [0, 1) hits, which 0 never does and 1 always.
bool reaction_due(double probability, double draw);

// The turn's post-processing: her relationship counts the turn, then the memory rows, the affinity
// pass, the insight chains and her reaction run side by side, then her relationship's scan. Nothing
// when the session is archived or its owner erased. Runs on a strand.
boost::asio::awaitable<void> run_with(PostProcessInputs inputs);

// Starts the turn's post-processing on the context of `executor` and returns at once.
void spawn_post_process(const boost::asio::any_io_executor& executor, PostProcessInputs inputs);

} // namespace eros::server::pipeline
