// SPDX-License-Identifier: MIT
#pragma once

// Upstream's reply arm (`run_stream_with`, `pipeline/stream.rs`) up to its `TurnFacts`: what she is
// doing once her answer stands, and what she wears for it.

#include "pipeline/scene.hpp"
#include "pipeline/turn.hpp"
#include "pipeline/turn_context.hpp"
#include "prompt/prompt.hpp"
#include "rng.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/store/repo/scene_state.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>
#include <string>

namespace eros::server::pipeline {

// What the turn's action, once accepted, puts her in.
struct PlacedAct {
  // The event of an accepted together action.
  std::optional<core::EventKind> kind;
  // The action's own words for it, and how far the user's `fkk` undresses the pair, whatever she
  // answered.
  std::optional<std::string> words;
  std::optional<core::Undress> undress;

  // The event as her state reads it. A view of `words`.
  [[nodiscard]] std::optional<prompt::Doing> doing() const&;
  [[nodiscard]] std::optional<prompt::Doing> doing() const&& = delete;
};

PlacedAct placed_act(const TurnContext& turn, std::optional<core::ActionResponse> response);

// Whether the turn starts a together event, and is not already in it.
boost::asio::awaitable<bool> starts_together(Turn turn, PlacedAct act);

// What the facts are made from besides the turn's context.
struct FactsAsk {
  core::ActionPlan plan;
  PlacedAct act;
  store::repo::scene_state::SceneBefore before;
  // `just_now` and `date`; the other lines are settled here.
  prompt::EventLines event_lines;
  std::optional<std::string> body_state;
  std::optional<std::string> needs;
  // Whether the scene director ran, what it gave, and whether the turn `starts_together`, which is
  // asked only while it does.
  bool directed = false;
  std::optional<scene::TurnScene> scene;
  bool starts = false;
};

// The facts of a turn that answers, but for the picture the user sent and the rewrite of their
// text, which come after. `rng` gives the pair's coin for a passion act on every turn, then
// another for an accepted `ask_wear`, then the last on a turn that neither her world, an ask nor an
// act dresses. A failed read counts as nothing found. Runs on a strand.
boost::asio::awaitable<turn::TurnFacts> settle_facts(Turn turn, FactsAsk ask, Rng* rng);

} // namespace eros::server::pipeline
