// SPDX-License-Identifier: MIT
#include "pipeline/turn_rules.hpp"

#include "pipeline/fail_open.hpp"
#include "pipeline/turn_context.hpp"
#include "rng.hpp"

#include "eros/core/events_fwd.hpp"
#include "eros/core/pde.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/store/repo/activity.hpp"

#include <boost/asio/awaitable.hpp>

#include <variant>

namespace eros::server::pipeline {

boost::asio::awaitable<TurnRules> settle_rules(Turn turn, Rng* rng) {
  const core::Event& event = turn->input.event;
  const core::PersonaTraits& traits = turn->traits;
  const core::Affinity& affinity = turn->input.affinity;
  const double chemistry = affinity.chemistry_score();

  const bool give_refused = core::refuses_give(event, traits, gen_f64(*rng));
  const bool romance_refused = core::romance_ruled_out(event, chemistry);
  const bool together_refused = core::together_ruled_out(event, traits.machine, chemistry);
  const bool world_refused = core::world_ruled_out(event, traits.setting);
  // A late period is not her period.
  const bool on_period =
      turn->current.cycle && turn->current.cycle->kind == core::EventKind::Period;
  const bool period_refused = !romance_refused && !together_refused && !world_refused &&
                              core::period_refuses(event, on_period, gen_f64(*rng));

  bool other_date_on = false;
  if (turn->message.action &&
      std::holds_alternative<core::UserAction::Date>(turn->message.action->value)) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    other_date_on = co_await read_or(
        store::repo::activity::date_on(turn->state.pool, turn->message.instance_id,
                                       turn->message.user_message_id, core::utc_now()),
        "date read");
  }
  const bool date_refused =
      core::date_ruled_out(event, affinity.bond_tier(), turn->offline_now || other_date_on);
  const bool genome = turn->input.persona.instance.genome_id.has_value();
  const bool status_refused = core::status_ruled_out(event, affinity.relationship.status, genome);

  TurnRules out;
  out.period_refused = period_refused;
  if (genome && !status_refused) {
    out.status_session = turn->relationship;
  }
  if (give_refused || romance_refused || together_refused || world_refused || period_refused ||
      date_refused || status_refused) {
    out.decided = core::ActionResponse::Refuse;
  } else {
    out.decided = core::taste_roll(event, traits, gen_f64(*rng));
  }
  co_return out;
}

} // namespace eros::server::pipeline
