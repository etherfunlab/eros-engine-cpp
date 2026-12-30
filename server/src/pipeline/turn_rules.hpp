// SPDX-License-Identifier: MIT
#pragma once

// Upstream's rules on a turn's action (`run_stream_with`, `pipeline/stream.rs`), settled before the
// judge is asked, so that it writes for the outcome.

#include "pipeline/turn_context.hpp"
#include "rng.hpp"

#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>

namespace eros::server::pipeline {

struct TurnRules {
  // The answer a rule gave the action; none leaves it to the judge.
  std::optional<core::ActionResponse> decided;
  // Her period refused it, which costs the pair nothing.
  bool period_refused = false;
  // The session whose status her answer may settle; none for a persona without a genome, or once
  // the status itself refused.
  std::optional<core::Uuid> status_session;

  bool operator==(const TurnRules&) const = default;
};

// Reads whether another date of hers is on, for an invitation alone. `rng` gives each roll its draw
// whether or not the turn has an action: the give's always, the period's when none of the rules on
// romance, on what the pair does together and on her world refused, and the taste's when no rule
// did.
boost::asio::awaitable<TurnRules> settle_rules(Turn turn, Rng* rng);

} // namespace eros::server::pipeline
