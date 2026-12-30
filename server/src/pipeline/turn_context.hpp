// SPDX-License-Identifier: MIT
#pragma once

// What a 1:1 turn has read of the pair before anything is decided. Every part of the turn reads
// it and none changes it.

#include "app_state.hpp"
#include "pipeline/stream.hpp"

#include "eros/core/effects.hpp"
#include "eros/core/events.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/types.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/events.hpp"

#include <memory>
#include <optional>
#include <vector>

namespace eros::server::pipeline {

struct TurnContext {
  AppState state;
  PersistedUserMessage message;
  core::DecisionInput input;
  // The session that holds the relationship's state: the inviting one on a date.
  core::Uuid relationship;
  bool on_date = false;
  // The pair as what the user starts reads it.
  core::PairRead pair;
  core::PersonaTraits traits;
  // The lingering effects of what she was given.
  std::vector<core::ActiveEffect> effects;
  // Her needs before the turn, read only with the judge.
  std::optional<core::Needs> prior_needs;
  store::repo::events::CurrentEvents current;
  bool offline_now = false;
  // Whether she may meet the turn with silence.
  bool ghosting = false;
};

// The parts of a turn are coroutines, each of which holds the context it reads.
using Turn = std::shared_ptr<const TurnContext>;

} // namespace eros::server::pipeline
