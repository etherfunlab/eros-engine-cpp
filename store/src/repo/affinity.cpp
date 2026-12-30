// SPDX-License-Identifier: MIT
#include "eros/store/repo/affinity.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/affinity_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/journal.hpp"
#include "eros/store/repo/session_archive.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace eros::store::repo::affinity {

namespace {

namespace asio = boost::asio;

// The two stored relationship columns as a `Relationship`. The table's CHECK admits only status
// keys, so another value is upstream's `expect` panic.
core::Relationship relationship_of(std::string_view status,
                                   std::optional<core::Timestamp> cold_war_since) {
  const auto parsed = core::RelationshipStatus_parse(status);
  if (!parsed) {
    throw std::logic_error("companion_affinity_relationship_status_check (0088)");
  }
  return core::Relationship{.status = *parsed, .cold_war_since = cold_war_since};
}

// `serde_json::to_value` of a core type.
template <class T> core::Value to_value(const T& value) {
  core::Json j;
  to_json(j, value);
  core::Value out(j);
  return out;
}

// `serde_json::from_value::<T>(stored?).ok()`.
template <class T> std::optional<T> from_value(const std::optional<core::Value>& stored) {
  if (!stored) {
    return std::nullopt;
  }
  try {
    return core::Json(*stored).get<T>();
  } catch (const core::Json::exception&) {
    return std::nullopt;
  }
}

// The `PendingDeltas` a stored balance holds: all-zero when it is absent or does not read.
core::PendingDeltas pending_of(const std::optional<core::Value>& stored) {
  return from_value<core::PendingDeltas>(stored).value_or(core::PendingDeltas{});
}

// The point-in-time snapshot written to `state_before` and `state_after`: the axes, the derived
// lines and tiers, the judge's levels, the ghost counters and the decay clock.
core::Value state_snapshot(const core::Affinity& a) {
  return core::Value{
      {"warmth", a.warmth},
      {"trust", a.trust},
      {"intrigue", a.intrigue},
      {"intimacy", a.intimacy},
      {"patience", a.patience},
      {"tension", a.tension},
      {"bond", a.bond_score()},
      {"chemistry", a.chemistry_score()},
      {"bond_tier", a.bond_tier_signed()},
      {"chem_tier", a.chem_tier_signed()},
      {"warmth_grade", a.warmth_grade},
      {"patience_grade", a.patience_grade},
      {"ghost_streak", a.ghost_streak},
      {"total_ghosts", a.total_ghosts},
      {"updated_at", core::format_rfc3339(a.updated_at)},
  };
}

// Multiply each positive delta on the four line axes by `scale`; negatives pass in full and the
// two endpoints are never scaled.
void scale_positive_line_deltas(core::AffinityDeltas& d, double scale) {
  for (double* axis : {&d.trust, &d.intrigue, &d.intimacy, &d.tension}) {
    if (*axis > 0.0) {
      *axis *= scale;
    }
  }
}

// Effective change: `after` less `before`, gating and clamping included.
core::AffinityDeltas effective_between(const core::Affinity& before, const core::Affinity& after) {
  return core::AffinityDeltas{
      .warmth = after.warmth - before.warmth,
      .trust = after.trust - before.trust,
      .intrigue = after.intrigue - before.intrigue,
      .intimacy = after.intimacy - before.intimacy,
      .patience = after.patience - before.patience,
      .tension = after.tension - before.tension,
  };
}

LineDeltas lines_between(const core::Affinity& before, const core::Affinity& after) {
  return LineDeltas{
      .bond = after.bond_score() - before.bond_score(),
      .chemistry = after.chemistry_score() - before.chemistry_score(),
  };
}

// Whether the chemistry label fell. By label: tier 1 and tier -1 share one, so that move is no
// fall.
bool chemistry_fell(const core::Affinity& before, const core::Affinity& after) {
  return rank(after.chemistry_label()) < rank(before.chemistry_label());
}

std::optional<core::Value> to_value(const std::optional<core::TurnLabelChanges>& changes) {
  if (!changes) {
    return std::nullopt;
  }
  return to_value(*changes);
}

// `UserAffinityRow`: `companion_affinity` joined to its instance's genome.
struct UserAffinityRow {
  AffinityRow affinity;
  std::optional<core::Uuid> genome_id;
};

std::expected<UserAffinityRow, Error> from_row(const Row& row,
                                               std::type_identity<UserAffinityRow> /*type*/) {
  RowReader r{row};
  return r.finish(UserAffinityRow{
      .affinity = r.flatten<AffinityRow>(),
      .genome_id = r.get<std::optional<core::Uuid>>("genome_id"),
  });
}

// The one SELECT behind `load` and `load_or_create_on`.
asio::awaitable<std::expected<std::optional<core::Affinity>, Error>>
load_on(Connection* connection, core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto row = co_await query_as<AffinityRow>(
                 "SELECT * FROM engine.companion_affinity WHERE session_id = $1")
                 .bind(session_id)
                 .fetch_optional(*connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return std::optional<core::Affinity>{};
  }
  co_return std::optional<core::Affinity>{(*row)->into_domain()};
}

// The load-then-insert behind `load_or_create` and `load_or_create_if_live`. A concurrent caller
// may win the insert; the loser reads back the winner's row.
asio::awaitable<std::expected<core::Affinity, Error>> load_or_create_on(Connection* connection,
                                                                        core::Uuid session_id,
                                                                        core::Uuid user_id,
                                                                        core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto existing = co_await load_on(connection, session_id);
  if (!existing) {
    co_return std::unexpected(std::move(existing.error()));
  }
  if (*existing) {
    co_return std::move(**existing);
  }
  auto row = co_await query_as<AffinityRow>(
                 "INSERT INTO engine.companion_affinity (session_id, user_id, instance_id) "
                 "VALUES ($1, $2, $3) ON CONFLICT (session_id) DO NOTHING RETURNING *")
                 .bind(session_id)
                 .bind(user_id)
                 .bind(instance_id)
                 .fetch_optional(*connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (*row) {
    co_return (*row)->into_domain();
  }
  auto winner = co_await load_on(connection, session_id);
  if (!winner) {
    co_return std::unexpected(std::move(winner.error()));
  }
  if (!*winner) {
    co_return std::unexpected(Error{.kind = ErrorKind::RowNotFound, .message = {}});
  }
  co_return std::move(**winner);
}

// Upstream's `GradedWrite`, its `Grading` in `activity_weight`: none for one chat turn, which
// carries the rule nudges and a refused action's lines; the weight for a date's verdict, which has
// neither.
struct GradedWrite {
  core::AxisGrades grades;
  std::optional<double> activity_weight;
  core::AffinityDeltas rule_deltas;
  std::vector<core::AffinityLine> tier_drop;
  double boost = 1.0;
  double growth_scale = 1.0;
  core::EndpointLevelReads levels;
  std::string event_type;
  core::Value context;
  std::optional<std::string> generation_id;
  std::optional<core::Value> llm_attempts;
  std::optional<core::Value> gateway_errors;
  std::optional<core::Uuid> user_message_id;
  std::optional<core::tz::Zone> journal_tz;
};

struct GradedResult {
  core::Affinity affinity;
  EventDeltas deltas;
  bool chem_fell = false;
};

// `write_graded`, on the row the caller locked: time decay, the grade pipeline, the row UPDATE,
// the event INSERT and the journal's label moves, all on `connection`; nothing here commits. The
// persisted state, what the event committed, and whether the chemistry label fell from the
// post-decay snapshot.
asio::awaitable<std::expected<GradedResult, Error>> write_graded(Connection* connection,
                                                                 AffinityRow locked, GradedWrite w,
                                                                 core::AffinityTuning tuning) {
  const core::PendingDeltas pending = pending_of(locked.pending_deltas);
  core::Affinity current = locked.into_domain();

  // Decay from the locked row, then snapshot the pre-delta baseline, the endpoints refreshed
  // first so their effective delta is this turn's alone.
  const double days =
      static_cast<double>((core::utc_now() - current.updated_at).num_minutes()) / (60.0 * 24.0);
  const double decay_factor =
      core::endpoint_time_decay(days, tuning.time_decay_rate, tuning.time_decay_floor);
  current.apply_time_decay();
  current.refresh_endpoints(tuning);
  const core::Affinity before_affinity = current;

  const core::GradeTurnOutcome outcome =
      w.activity_weight
          ? core::grade_weighted(current, w.grades, pending, w.boost, tuning, *w.activity_weight)
          : core::grade_turn(current, w.grades, w.rule_deltas, pending, w.boost, tuning);
  // The damper trims growth that would land; the cut part is gone, not parked in the balance.
  core::AffinityDeltas committed = outcome.committed;
  scale_positive_line_deltas(committed, w.growth_scale);
  current.apply_deltas(committed);
  core::PendingDeltas pending_after = outcome.pending;
  // A refused action: its line lands one tier below the pre-turn position and keeps nothing
  // buffered.
  for (const core::AffinityLine line : w.tier_drop) {
    current.drop_line_tier(before_affinity, line);
    pending_after.clear_line(line);
  }
  // A date moves each line at most one tier from where it stood; what the cap cuts off is
  // discarded, not buffered.
  std::vector<std::string> capped;
  if (w.activity_weight) {
    for (const core::AffinityLine line :
         {core::AffinityLine::Bond, core::AffinityLine::Chemistry}) {
      if (current.cap_line_shift(before_affinity, line)) {
        pending_after.clear_line(line);
        capped.emplace_back(core::as_str(line));
      }
    }
  }

  // Judge-owned levels: a value overwrites the stored level, none holds it.
  if (w.levels.warmth) {
    current.warmth_grade = std::clamp<std::int16_t>(*w.levels.warmth, 1, 3);
  }
  if (w.levels.patience) {
    current.patience_grade = std::clamp<std::int16_t>(*w.levels.patience, 1, 3);
  }
  current.refresh_endpoints(tuning);

  EventDeltas committed_deltas{
      .effective = effective_between(before_affinity, current),
      .lines = lines_between(before_affinity, current),
      .label_changes = core::diff_labels(before_affinity, current),
  };

  // The tier columns are the engine's result projected for SQL consumers: written, never read.
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto returned = co_await query_scalar<core::Timestamp>(
                      "UPDATE engine.companion_affinity SET warmth = $2, trust = $3, intrigue = "
                      "$4, intimacy = $5, patience = $6, tension = $7, warmth_grade = $8, "
                      "patience_grade = $9, bond_tier = $10, chem_tier = $11, pending_deltas = "
                      "$12, updated_at = now() WHERE id = $1 RETURNING updated_at")
                      .bind(current.id)
                      .bind(current.warmth)
                      .bind(current.trust)
                      .bind(current.intrigue)
                      .bind(current.intimacy)
                      .bind(current.patience)
                      .bind(current.tension)
                      .bind(current.warmth_grade)
                      .bind(current.patience_grade)
                      .bind(std::int16_t{current.bond_tier_signed()})
                      .bind(std::int16_t{current.chem_tier_signed()})
                      .bind(to_value(pending_after))
                      .fetch_one(*connection);
  if (!returned) {
    co_return std::unexpected(std::move(returned.error()));
  }
  // The row's own `now()`: the decay baseline a replay measures the next gap from.
  current.updated_at = *returned;

  // The engine owns these keys and writes them whatever the caller supplied; a context that is
  // no object is kept under `caller`.
  core::Value context;
  if (w.context.is_object()) {
    context = std::move(w.context);
  } else if (w.context.is_null()) {
    context = core::Value::object();
  } else {
    context = core::Value{{"caller", std::move(w.context)}};
  }
  context["grades"] = to_value(w.grades);
  context.erase("effective_grades");
  context["pending_after"] = to_value(pending_after);
  if (w.tier_drop.empty()) {
    context.erase("tier_drop");
  } else if (w.tier_drop.size() == 1) {
    context["tier_drop"] = std::string(core::as_str(w.tier_drop.front()));
  } else {
    context["tier_drop"] = "both";
  }
  if (!capped.empty()) {
    context["capped"] = capped;
  }
  if (w.growth_scale != 1.0) {
    context["growth_scale"] = w.growth_scale;
  } else {
    context.erase("growth_scale");
  }
  if (w.levels.warmth) {
    context["warmth_grade"] = *w.levels.warmth;
  }
  if (w.levels.patience) {
    context["patience_grade"] = *w.levels.patience;
  }
  context["boost_warmth"] = core::endpoint_boost(current.chemistry_score());
  context["boost_patience"] = core::endpoint_boost(current.bond_score());
  context["decay_factor"] = decay_factor;
  context["units"] = core::Value{
      {"bond", tuning.grade_unit_bond},
      {"chem", tuning.grade_unit_chem},
  };
  if (!outcome.cross_penalty_assessed.is_zero()) {
    context["cross_penalty_assessed"] = to_value(outcome.cross_penalty_assessed);
  } else {
    context.erase("cross_penalty_assessed");
  }

  // `before_affinity` is post-decay and pre-delta, so `state_after - state_before` is
  // `effective_deltas` within a row.
  auto event_id =
      co_await query_scalar<core::Uuid>(
          "INSERT INTO engine.companion_affinity_events (affinity_id, event_type, deltas, "
          "effective_deltas, label_changes, effective_line_deltas, context, state_before, "
          "state_after, generation_id, llm_attempts, gateway_errors, user_message_id) VALUES ($1, "
          "$2, $3, $4, $5, $6, $7, $8, $9, $10, $11, $12, $13) RETURNING id")
          .bind(current.id)
          .bind(w.event_type)
          .bind(to_value(outcome.raw))
          .bind(to_value(committed_deltas.effective))
          .bind(to_value(committed_deltas.label_changes))
          .bind(to_value(committed_deltas.lines))
          .bind(context)
          .bind(state_snapshot(before_affinity))
          .bind(state_snapshot(current))
          .bind(w.generation_id)
          .bind(w.llm_attempts)
          .bind(w.gateway_errors)
          .bind(w.user_message_id)
          .fetch_one(*connection);
  if (!event_id) {
    co_return std::unexpected(std::move(event_id.error()));
  }

  // The journal's tier moments ride the same transaction as the event row they point at.
  auto moved =
      co_await journal::record_label_moves(*connection, before_affinity, current, *event_id,
                                           journal::local_date(core::utc_now(), w.journal_tz));
  if (!moved) {
    co_return std::unexpected(std::move(moved.error()));
  }

  const bool chem_fell = chemistry_fell(before_affinity, current);
  co_return GradedResult{
      .affinity = std::move(current),
      .deltas = std::move(committed_deltas),
      .chem_fell = chem_fell,
  };
}

asio::awaitable<std::expected<PersistedAffinity, Error>>
life_choice_drop(Connection* connection, core::Uuid session_id, core::Uuid choice_id,
                 std::string resolution, std::vector<core::AffinityLine> lines,
                 core::AffinityTuning tuning) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto locked = co_await query_as<AffinityRow>(
                    "SELECT * FROM engine.companion_affinity WHERE session_id = $1 FOR UPDATE")
                    .bind(session_id)
                    .fetch_one(*connection);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  core::PendingDeltas pending_after = pending_of(locked->pending_deltas);
  core::Affinity current = locked->into_domain();
  current.apply_time_decay();
  current.refresh_endpoints(tuning);
  const core::Affinity before = current;
  for (const core::AffinityLine line : lines) {
    current.drop_line_tier(before, line);
    pending_after.clear_line(line);
  }
  // The endpoints follow the dropped lines undecayed: the absence gap is already in `before`.
  current.updated_at = core::utc_now();
  current.refresh_endpoints(tuning);

  auto returned = co_await query_scalar<core::Timestamp>(
                      "UPDATE engine.companion_affinity SET warmth = $2, trust = $3, intrigue = "
                      "$4, intimacy = $5, patience = $6, tension = $7, warmth_grade = $8, "
                      "patience_grade = $9, bond_tier = $10, chem_tier = $11, pending_deltas = "
                      "$12, updated_at = now() WHERE id = $1 RETURNING updated_at")
                      .bind(current.id)
                      .bind(current.warmth)
                      .bind(current.trust)
                      .bind(current.intrigue)
                      .bind(current.intimacy)
                      .bind(current.patience)
                      .bind(current.tension)
                      .bind(current.warmth_grade)
                      .bind(current.patience_grade)
                      .bind(std::int16_t{current.bond_tier_signed()})
                      .bind(std::int16_t{current.chem_tier_signed()})
                      .bind(to_value(pending_after))
                      .fetch_one(*connection);
  if (!returned) {
    co_return std::unexpected(std::move(returned.error()));
  }
  current.updated_at = *returned;

  // No judge ran: the drop is the whole raw change, so `deltas` carries what `effective_deltas`
  // does.
  const core::Value context{
      {"life_choice", std::move(resolution)},
      {"choice_id", choice_id.to_string()},
  };
  auto event_id =
      co_await query_scalar<core::Uuid>(
          "INSERT INTO engine.companion_affinity_events (affinity_id, event_type, deltas, "
          "effective_deltas, label_changes, effective_line_deltas, context, state_before, "
          "state_after) VALUES ($1, 'life_choice', $2, $2, $3, $4, $5, $6, $7) RETURNING id")
          .bind(current.id)
          .bind(to_value(effective_between(before, current)))
          .bind(to_value(core::diff_labels(before, current)))
          .bind(to_value(lines_between(before, current)))
          .bind(context)
          .bind(state_snapshot(before))
          .bind(state_snapshot(current))
          .fetch_one(*connection);
  if (!event_id) {
    co_return std::unexpected(std::move(event_id.error()));
  }
  // A drop only takes journal rows back, so the date, which dates new ones, is moot.
  auto moved = co_await journal::record_label_moves(
      *connection, before, current, *event_id, journal::local_date(core::utc_now(), std::nullopt));
  if (!moved) {
    co_return std::unexpected(std::move(moved.error()));
  }
  const bool chem_fell = chemistry_fell(before, current);
  co_return PersistedAffinity{.affinity = std::move(current), .chem_fell = chem_fell};
}

asio::awaitable<std::expected<std::optional<core::Relationship>, Error>>
relationship_for_update(Connection* connection, core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto row = co_await query_as<std::tuple<std::string, std::optional<core::Timestamp>>>(
                 "SELECT relationship_status, cold_war_since FROM engine.companion_affinity WHERE "
                 "session_id = $1 FOR UPDATE")
                 .bind(session_id)
                 .fetch_optional(*connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return std::optional<core::Relationship>{};
  }
  co_return std::optional<core::Relationship>{
      relationship_of(std::get<0>(**row), std::get<1>(**row))};
}

// `write_break_up_in_tx`: the move to `to` and what an accepted break-up costs, on the one
// `relationship` event: chemistry lands on `BREAK_UP_CHEMISTRY` unless it is already below zero,
// and its threshold-gate balance is cleared. The decay clock moves, as the decay it restarts was
// just applied.
asio::awaitable<std::expected<RelationshipWrite, Error>>
write_break_up(Connection* connection, core::Uuid session_id, core::Relationship to,
               core::Value context, std::optional<core::Uuid> user_message_id,
               core::AffinityTuning tuning) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto locked = co_await query_as<AffinityRow>(
                    "SELECT * FROM engine.companion_affinity WHERE session_id = $1 FOR UPDATE")
                    .bind(session_id)
                    .fetch_optional(*connection);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  if (!*locked) {
    co_return RelationshipWrite{};
  }
  core::PendingDeltas pending_after = pending_of((*locked)->pending_deltas);
  core::Affinity current = (*locked)->into_domain();
  current.apply_time_decay();
  current.refresh_endpoints(tuning);
  const core::Affinity before = current;
  current.break_up_chemistry();
  pending_after.clear_line(core::AffinityLine::Chemistry);
  current.relationship = to;
  // The endpoints follow the line undecayed: the absence gap is already in `before`.
  current.updated_at = core::utc_now();
  current.refresh_endpoints(tuning);

  auto returned = co_await query_scalar<core::Timestamp>(
                      "UPDATE engine.companion_affinity SET warmth = $2, trust = $3, intrigue = "
                      "$4, intimacy = $5, patience = $6, tension = $7, bond_tier = $8, chem_tier = "
                      "$9, pending_deltas = $10, relationship_status = $11, cold_war_since = $12, "
                      "updated_at = now() WHERE id = $1 RETURNING updated_at")
                      .bind(current.id)
                      .bind(current.warmth)
                      .bind(current.trust)
                      .bind(current.intrigue)
                      .bind(current.intimacy)
                      .bind(current.patience)
                      .bind(current.tension)
                      .bind(std::int16_t{current.bond_tier_signed()})
                      .bind(std::int16_t{current.chem_tier_signed()})
                      .bind(to_value(pending_after))
                      .bind(core::as_str(to.status))
                      .bind(to.cold_war_since)
                      .fetch_one(*connection);
  if (!returned) {
    co_return std::unexpected(std::move(returned.error()));
  }
  current.updated_at = *returned;

  auto event_id = co_await query_scalar<core::Uuid>(
                      "INSERT INTO engine.companion_affinity_events (affinity_id, event_type, "
                      "deltas, effective_deltas, label_changes, effective_line_deltas, context, "
                      "state_before, state_after, user_message_id) VALUES ($1, 'relationship', $2, "
                      "$2, $3, $4, $5, $6, $7, $8) RETURNING id")
                      .bind(current.id)
                      .bind(to_value(effective_between(before, current)))
                      .bind(to_value(core::diff_labels(before, current)))
                      .bind(to_value(lines_between(before, current)))
                      .bind(context)
                      .bind(state_snapshot(before))
                      .bind(state_snapshot(current))
                      .bind(user_message_id)
                      .fetch_one(*connection);
  if (!event_id) {
    co_return std::unexpected(std::move(event_id.error()));
  }
  // A fall only takes journal rows back, so the date, which dates new ones, is moot.
  auto moved = co_await journal::record_label_moves(
      *connection, before, current, *event_id, journal::local_date(core::utc_now(), std::nullopt));
  if (!moved) {
    co_return std::unexpected(std::move(moved.error()));
  }
  co_return RelationshipWrite{.wrote = true, .chem_fell = chemistry_fell(before, current)};
}

asio::awaitable<std::expected<RelationshipWrite, Error>>
write_relationship(Connection* connection, core::Uuid session_id, core::Relationship from,
                   core::Relationship to, RelationshipCause cause, core::AffinityTuning tuning) {
  if (from == to) {
    co_return RelationshipWrite{};
  }
  core::Value context{
      {"from", std::string(core::as_str(from.status))},
      {"to", std::string(core::as_str(to.status))},
  };
  if (from.cold_war() != to.cold_war()) {
    context["cold_war"] = to.cold_war() ? "entered" : "ended";
  }
  std::optional<core::Uuid> user_message_id;
  if (const auto* choice = std::get_if<RelationshipCause::Choice>(&cause.value)) {
    context["choice_id"] = choice->choice_id.to_string();
  } else if (const auto* message = std::get_if<RelationshipCause::UserMessage>(&cause.value)) {
    user_message_id = message->message_id;
  }
  if (core::is_breakable(from.status) && to.status == core::RelationshipStatus::Ex) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_return co_await write_break_up(connection, session_id, to, std::move(context),
                                      user_message_id, tuning);
  }
  auto affinity_id = co_await query_scalar<core::Uuid>(
                         "UPDATE engine.companion_affinity SET relationship_status = $2, "
                         "cold_war_since = $3 WHERE session_id = $1 RETURNING id")
                         .bind(session_id)
                         .bind(core::as_str(to.status))
                         .bind(to.cold_war_since)
                         .fetch_optional(*connection);
  if (!affinity_id) {
    co_return std::unexpected(std::move(affinity_id.error()));
  }
  if (!*affinity_id) {
    co_return RelationshipWrite{};
  }
  auto inserted =
      co_await query("INSERT INTO engine.companion_affinity_events (affinity_id, event_type, "
                     "context, user_message_id) VALUES ($1, 'relationship', $2, $3)")
          .bind(**affinity_id)
          .bind(context)
          .bind(user_message_id)
          .execute(*connection);
  if (!inserted) {
    co_return std::unexpected(std::move(inserted.error()));
  }
  co_return RelationshipWrite{.wrote = true, .chem_fell = false};
}

asio::awaitable<std::expected<std::optional<std::pair<core::Affinity, EventDeltas>>, Error>>
persist_activity(Connection* connection, core::Uuid session_id, ActivityVerdict v,
                 core::AffinityTuning tuning) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto locked = co_await query_as<AffinityRow>(
                    "SELECT * FROM engine.companion_affinity WHERE session_id = $1 FOR UPDATE")
                    .bind(session_id)
                    .fetch_optional(*connection);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  if (!*locked) {
    co_return std::optional<std::pair<core::Affinity, EventDeltas>>{};
  }
  core::Value context{
      {"activity_id", v.activity_id.to_string()},
      {"turns", v.turns},
      {"weight", v.weight},
      {"reason", std::move(v.reason)},
  };
  auto written = co_await write_graded(connection, std::move(**locked),
                                       GradedWrite{
                                           .grades = v.grades,
                                           .activity_weight = v.weight,
                                           .rule_deltas = core::AffinityDeltas(),
                                           .tier_drop = {},
                                           .boost = v.boost,
                                           .growth_scale = v.growth_scale,
                                           .levels = v.levels,
                                           .event_type = "activity",
                                           .context = std::move(context),
                                           .generation_id = std::move(v.generation_id),
                                           .llm_attempts = std::move(v.llm_attempts),
                                           .gateway_errors = std::move(v.gateway_errors),
                                           .user_message_id = std::nullopt,
                                           .journal_tz = v.journal_tz,
                                       },
                                       tuning);
  if (!written) {
    co_return std::unexpected(std::move(written.error()));
  }
  // A date's settlement ends no event, so its fall is not read.
  co_return std::optional{std::pair{std::move(written->affinity), std::move(written->deltas)}};
}

} // namespace

core::Affinity AffinityRow::into_domain() const {
  return core::Affinity{
      .id = id,
      .session_id = session_id,
      .user_id = user_id,
      .instance_id = instance_id,
      .warmth = warmth,
      .trust = trust,
      .intrigue = intrigue,
      .intimacy = intimacy,
      .patience = patience,
      .tension = tension,
      .warmth_grade = warmth_grade,
      .patience_grade = patience_grade,
      .ghost_streak = ghost_streak,
      .last_ghost_at = last_ghost_at,
      .total_ghosts = total_ghosts,
      .feeling_clause = feeling_clause,
      .feeling_clause_at = feeling_clause_at,
      .relationship = relationship_of(relationship_status, cold_war_since),
      .created_at = created_at,
      .updated_at = updated_at,
  };
}

core::Affinity to_domain(const AffinityRow& row) { return row.into_domain(); }

void to_json(core::Json& j, const LineDeltas& value) {
  j = core::Json::object();
  j["bond"] = value.bond;
  j["chemistry"] = value.chemistry;
}

void from_json(const core::Json& j, LineDeltas& value) {
  value = core::detail::read_struct(j, [](core::detail::Fields& fields) {
    return LineDeltas{
        .bond = fields.required<double>("bond"),
        .chemistry = fields.required<double>("chemistry"),
    };
  });
}

std::optional<EventDeltas>
EventDeltas::from_columns(const std::optional<core::Value>& effective,
                          const std::optional<core::Value>& lines,
                          const std::optional<core::Value>& label_changes) {
  const auto committed = from_value<core::AffinityDeltas>(effective);
  const auto line_deltas = from_value<LineDeltas>(lines);
  if (!committed || !line_deltas) {
    return std::nullopt;
  }
  return EventDeltas{
      .effective = *committed,
      .lines = *line_deltas,
      .label_changes = from_value<core::TurnLabelChanges>(label_changes),
  };
}

std::expected<AffinityEventRow, Error> from_row(const Row& row,
                                                std::type_identity<AffinityEventRow> /*type*/) {
  RowReader r{row};
  return r.finish(AffinityEventRow{
      .id = r.get<core::Uuid>("id"),
      .event_type = r.get<std::string>("event_type"),
      .deltas = r.get<core::Value>("deltas"),
      .effective_deltas = r.get<std::optional<core::Value>>("effective_deltas"),
      .label_changes = r.get<std::optional<core::Value>>("label_changes"),
      .effective_line_deltas = r.get<std::optional<core::Value>>("effective_line_deltas"),
      .state_before = r.get<std::optional<core::Value>>("state_before"),
      .state_after = r.get<std::optional<core::Value>>("state_after"),
      .user_message_id = r.get<std::optional<core::Uuid>>("user_message_id"),
      .created_at = r.get<core::Timestamp>("created_at"),
  });
}

std::expected<AffinityRow, Error> from_row(const Row& row,
                                           std::type_identity<AffinityRow> /*type*/) {
  RowReader r{row};
  return r.finish(AffinityRow{
      .id = r.get<core::Uuid>("id"),
      .session_id = r.get<core::Uuid>("session_id"),
      .user_id = r.get<core::Uuid>("user_id"),
      .instance_id = r.get<core::Uuid>("instance_id"),
      .warmth = r.get<double>("warmth"),
      .trust = r.get<double>("trust"),
      .intrigue = r.get<double>("intrigue"),
      .intimacy = r.get<double>("intimacy"),
      .patience = r.get<double>("patience"),
      .tension = r.get<double>("tension"),
      .warmth_grade = r.get<std::int16_t>("warmth_grade"),
      .patience_grade = r.get<std::int16_t>("patience_grade"),
      .ghost_streak = r.get<std::int32_t>("ghost_streak"),
      .last_ghost_at = r.get<std::optional<core::Timestamp>>("last_ghost_at"),
      .total_ghosts = r.get<std::int32_t>("total_ghosts"),
      .feeling_clause = r.get<std::optional<std::string>>("feeling_clause"),
      .feeling_clause_at = r.get<std::optional<core::Timestamp>>("feeling_clause_at"),
      .pending_deltas = r.get<std::optional<core::Value>>("pending_deltas"),
      .relationship_status = r.get<std::string>("relationship_status"),
      .cold_war_since = r.get<std::optional<core::Timestamp>>("cold_war_since"),
      .created_at = r.get<core::Timestamp>("created_at"),
      .updated_at = r.get<core::Timestamp>("updated_at"),
  });
}

asio::awaitable<std::expected<std::optional<core::Affinity>, Error>> load(Pool pool,
                                                                          core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await load_on(&**connection, session_id);
}

asio::awaitable<std::expected<std::optional<core::Affinity>, Error>>
load_latest_for_pair(Pool pool, core::Uuid user_id, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row =
      co_await query_as<AffinityRow>("SELECT * FROM engine.companion_affinity WHERE user_id = $1 "
                                     "AND instance_id = $2 ORDER BY updated_at DESC LIMIT 1")
          .bind(user_id)
          .bind(instance_id)
          .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return std::optional<core::Affinity>{};
  }
  co_return std::optional<core::Affinity>{(*row)->into_domain()};
}

asio::awaitable<std::expected<std::vector<UserAffinity>, Error>>
list_for_user(Pool pool, core::Uuid user_id,
              std::optional<std::pair<core::Timestamp, core::Uuid>> after, std::int64_t limit) {
  // Two statements, not one with a `$2 IS NULL OR` guard: unconditional, the row comparison is an
  // index range condition under a generic plan.
  auto page = query_as<UserAffinityRow>(
      "SELECT ca.*, pi.genome_id FROM engine.companion_affinity ca JOIN engine.persona_instances "
      "pi ON pi.id = ca.instance_id WHERE ca.user_id = $1 ORDER BY ca.updated_at DESC, "
      "ca.session_id DESC LIMIT $2");
  if (after) {
    page = query_as<UserAffinityRow>(
        "SELECT ca.*, pi.genome_id FROM engine.companion_affinity ca JOIN engine.persona_instances "
        "pi ON pi.id = ca.instance_id WHERE ca.user_id = $1 AND (ca.updated_at, ca.session_id) < "
        "($2::timestamptz, $3::uuid) ORDER BY ca.updated_at DESC, ca.session_id DESC LIMIT $4");
    page = std::move(page).bind(user_id).bind(after->first).bind(after->second).bind(limit);
  } else {
    page = std::move(page).bind(user_id).bind(limit);
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows = co_await std::move(page).fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::vector<UserAffinity> out;
  out.reserve(rows->size());
  for (const UserAffinityRow& r : *rows) {
    out.push_back(UserAffinity{.affinity = r.affinity.into_domain(), .genome_id = r.genome_id});
  }
  co_return out;
}

asio::awaitable<std::expected<core::Affinity, Error>>
load_or_create(Pool pool, core::Uuid session_id, core::Uuid user_id, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await load_or_create_on(&**connection, session_id, user_id, instance_id);
}

asio::awaitable<std::expected<std::optional<core::Affinity>, Error>>
load_or_create_if_live(Pool pool, core::Uuid session_id, core::Uuid user_id,
                       core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An early return past `begin` returns the connection inside the transaction: the pool closes
  // it and the server rolls the transaction back, as dropping sqlx's `Transaction` does.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto live = co_await session_archive::lock_live_session(**connection, session_id);
  if (!live) {
    co_return std::unexpected(std::move(live.error()));
  }
  if (!*live) {
    co_return std::optional<core::Affinity>{};
  }
  auto affinity = co_await load_or_create_on(&**connection, session_id, user_id, instance_id);
  if (!affinity) {
    co_return std::unexpected(std::move(affinity.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return std::optional<core::Affinity>{std::move(*affinity)};
}

asio::awaitable<std::expected<std::vector<AffinityEventRow>, Error>>
list_events(Pool pool, core::Uuid session_id, std::int64_t limit, std::int64_t offset,
            std::optional<std::string> event_type) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<AffinityEventRow>(
      "SELECT e.id, e.event_type, e.deltas, e.effective_deltas, e.label_changes, "
      "e.effective_line_deltas, e.state_before, e.state_after, e.user_message_id, e.created_at "
      "FROM engine.companion_affinity_events e JOIN engine.companion_affinity a ON a.id = "
      "e.affinity_id WHERE a.session_id = $1 AND ($4::text IS NULL OR e.event_type = $4) ORDER BY "
      "e.created_at DESC, e.id DESC LIMIT $2 OFFSET $3")
      .bind(session_id)
      .bind(limit)
      .bind(offset)
      .bind(event_type)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::optional<AffinityEventRow>, Error>>
latest_turn_event(Pool pool, core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<AffinityEventRow>(
      "SELECT e.id, e.event_type, e.deltas, e.effective_deltas, e.label_changes, "
      "e.effective_line_deltas, e.state_before, e.state_after, e.user_message_id, e.created_at "
      "FROM engine.companion_affinity_events e JOIN engine.companion_affinity a ON a.id = "
      "e.affinity_id WHERE a.session_id = $1 AND e.event_type IN ('message', 'gift', 'proactive', "
      "'ghost') ORDER BY e.created_at DESC, e.id DESC LIMIT 1")
      .bind(session_id)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<std::vector<JudgedEndpoints>, Error>>
last_judged_endpoints(Pool pool, core::Uuid session_id, std::optional<core::Timestamp> since,
                      std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows =
      co_await query_as<std::tuple<double, double, std::int16_t>>(
          "SELECT (e.state_after->>'warmth')::float8, (e.state_after->>'patience')::float8, "
          "COALESCE((e.state_after->>'patience_grade')::int2, 2::int2) FROM "
          "engine.companion_affinity_events e JOIN engine.companion_affinity a ON a.id = "
          "e.affinity_id WHERE a.session_id = $1 AND e.event_type = 'message' AND "
          "e.generation_id IS NOT NULL AND e.context->>'eval_skip_reason' IS NULL AND "
          "e.state_after->>'warmth' IS NOT NULL AND e.state_after->>'patience' IS NOT "
          "NULL AND ($2::timestamptz IS NULL OR e.created_at > $2) ORDER BY e.created_at "
          "DESC, e.id DESC LIMIT $3")
          .bind(session_id)
          .bind(since)
          .bind(limit)
          .fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::vector<JudgedEndpoints> out;
  out.reserve(rows->size());
  for (const auto& [warmth, patience, patience_grade] : *rows) {
    out.push_back(
        JudgedEndpoints{.warmth = warmth, .patience = patience, .patience_grade = patience_grade});
  }
  co_return out;
}

asio::awaitable<std::expected<std::optional<core::Timestamp>, Error>>
latest_status_change(Pool pool, core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<std::optional<core::Timestamp>>(
      "SELECT max(e.created_at) FROM engine.companion_affinity_events e JOIN "
      "engine.companion_affinity a ON a.id = e.affinity_id WHERE a.session_id = $1 AND "
      "e.event_type = 'relationship' AND e.context->>'from' <> e.context->>'to'")
      .bind(session_id)
      .fetch_one(**connection);
}

asio::awaitable<std::expected<std::vector<std::string>, Error>>
recent_emotional_reasons(Pool pool, core::Uuid session_id, core::Uuid before_message_id,
                         std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows = co_await query_as<std::tuple<std::optional<std::string>>>(
                  "SELECT e.context->>'affinity_reason' FROM engine.companion_affinity_events e "
                  "JOIN engine.companion_affinity a ON a.id = e.affinity_id WHERE a.session_id = "
                  "$1 AND e.created_at < (SELECT sent_at FROM engine.chat_messages WHERE id = $2) "
                  "AND e.event_type IN ('message', 'gift') AND e.context->>'affinity_reason' IS "
                  "NOT NULL AND length(trim(e.context->>'affinity_reason')) > 0 ORDER BY "
                  "e.created_at DESC, e.id DESC LIMIT $3")
                  .bind(session_id)
                  .bind(before_message_id)
                  .bind(limit)
                  .fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::vector<std::string> reasons;
  for (auto& [reason] : *rows) {
    if (reason) {
      reasons.push_back(std::move(*reason));
    }
  }
  co_return reasons;
}

asio::awaitable<std::expected<std::vector<std::string>, Error>>
recent_reasons(Pool pool, core::Uuid session_id, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows = co_await query_as<std::tuple<std::optional<std::string>>>(
                  "SELECT e.context->>'affinity_reason' FROM engine.companion_affinity_events e "
                  "JOIN engine.companion_affinity a ON a.id = e.affinity_id WHERE a.session_id = "
                  "$1 AND e.event_type IN ('message', 'gift') AND e.context->>'affinity_reason' IS "
                  "NOT NULL AND length(trim(e.context->>'affinity_reason')) > 0 ORDER BY "
                  "e.created_at DESC, e.id DESC LIMIT $2")
                  .bind(session_id)
                  .bind(limit)
                  .fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::vector<std::string> reasons;
  for (auto& [reason] : *rows) {
    if (reason) {
      reasons.push_back(std::move(*reason));
    }
  }
  co_return reasons;
}

asio::awaitable<std::expected<void, Error>>
set_feeling_clause(Pool pool, core::Uuid session_id, std::string clause, core::Timestamp as_of) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done = co_await query("UPDATE engine.companion_affinity SET feeling_clause = $2, "
                             "feeling_clause_at = $3 WHERE session_id = $1 AND (feeling_clause_at "
                             "IS NULL OR feeling_clause_at <= $3)")
                  .bind(session_id)
                  .bind(clause)
                  .bind(as_of)
                  .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<PersistedAffinity, Error>> persist_with_event(
    Pool pool, core::Affinity affinity, core::AxisGrades grades, core::AffinityDeltas rule_deltas,
    double boost, core::AffinityTuning tuning, std::string event_type, core::Value context,
    std::optional<std::string> generation_id, core::EndpointLevelReads levels,
    std::optional<core::Value> llm_attempts, std::optional<core::Value> gateway_errors,
    std::optional<core::Uuid> user_message_id, std::vector<core::AffinityLine> tier_drop,
    double growth_scale, std::optional<core::tz::Zone> journal_tz) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An error past `begin` returns the connection inside the transaction: the pool closes it and
  // the server rolls the transaction back.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  // Lock the row and read the freshest committed values inside the transaction.
  auto locked = co_await query_as<AffinityRow>(
                    "SELECT * FROM engine.companion_affinity WHERE id = $1 FOR UPDATE")
                    .bind(affinity.id)
                    .fetch_one(**connection);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  auto written = co_await write_graded(&**connection, std::move(*locked),
                                       GradedWrite{
                                           .grades = grades,
                                           .activity_weight = std::nullopt,
                                           .rule_deltas = rule_deltas,
                                           .tier_drop = std::move(tier_drop),
                                           .boost = boost,
                                           .growth_scale = growth_scale,
                                           .levels = levels,
                                           .event_type = std::move(event_type),
                                           .context = std::move(context),
                                           .generation_id = std::move(generation_id),
                                           .llm_attempts = std::move(llm_attempts),
                                           .gateway_errors = std::move(gateway_errors),
                                           .user_message_id = user_message_id,
                                           .journal_tz = journal_tz,
                                       },
                                       tuning);
  if (!written) {
    co_return std::unexpected(std::move(written.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return PersistedAffinity{
      .affinity = std::move(written->affinity),
      .chem_fell = written->chem_fell,
  };
}

asio::awaitable<std::expected<core::Affinity, Error>>
record_ghost(Pool pool, core::Affinity affinity, std::optional<core::Uuid> user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An error past `begin` returns the connection inside the transaction: the pool closes it and
  // the server rolls the transaction back.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto before = co_await query_as<AffinityRow>(
                    "SELECT * FROM engine.companion_affinity WHERE id = $1 FOR UPDATE")
                    .bind(affinity.id)
                    .fetch_one(**connection);
  if (!before) {
    co_return std::unexpected(std::move(before.error()));
  }
  auto after = co_await query_as<AffinityRow>(
                   "UPDATE engine.companion_affinity SET ghost_streak = ghost_streak + 1, "
                   "total_ghosts = total_ghosts + 1, last_ghost_at = now(), updated_at = now() "
                   "WHERE id = $1 RETURNING *")
                   .bind(affinity.id)
                   .fetch_one(**connection);
  if (!after) {
    co_return std::unexpected(std::move(after.error()));
  }
  core::Affinity persisted = after->into_domain();
  const core::Value zero_line{{"bond", 0.0}, {"chemistry", 0.0}};
  // No axis moves: the two snapshots differ on the counters and on `updated_at`, the decay clock
  // a ghost resets.
  auto inserted = co_await query("INSERT INTO engine.companion_affinity_events (affinity_id, "
                                 "event_type, deltas, effective_deltas, effective_line_deltas, "
                                 "context, state_before, state_after, user_message_id) VALUES "
                                 "($1, 'ghost', '{}'::jsonb, $2, $3, '{}'::jsonb, $4, $5, $6)")
                      .bind(affinity.id)
                      .bind(to_value(core::AffinityDeltas{}))
                      .bind(zero_line)
                      .bind(state_snapshot(before->into_domain()))
                      .bind(state_snapshot(persisted))
                      .bind(user_message_id)
                      .execute(**connection);
  if (!inserted) {
    co_return std::unexpected(std::move(inserted.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return persisted;
}

asio::awaitable<std::expected<PersistedAffinity, Error>>
persist_life_choice_drop_in_tx(Connection& connection, core::Uuid session_id, core::Uuid choice_id,
                               std::string resolution, std::vector<core::AffinityLine> lines,
                               core::AffinityTuning tuning) {
  return life_choice_drop(&connection, session_id, choice_id, std::move(resolution),
                          std::move(lines), tuning);
}

asio::awaitable<std::expected<PersistedAffinity, Error>>
persist_life_choice_drop(Pool pool, core::Uuid session_id, core::Uuid choice_id,
                         std::string resolution, std::vector<core::AffinityLine> lines,
                         core::AffinityTuning tuning) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An early return past `begin` returns the connection inside the transaction: the pool closes
  // it and the server rolls the transaction back, as dropping sqlx's `Transaction` does.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto dropped = co_await life_choice_drop(&**connection, session_id, choice_id,
                                           std::move(resolution), std::move(lines), tuning);
  if (!dropped) {
    co_return std::unexpected(std::move(dropped.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return std::move(*dropped);
}

asio::awaitable<std::expected<std::optional<core::Relationship>, Error>>
relationship_for_update_in_tx(Connection& connection, core::Uuid session_id) {
  return relationship_for_update(&connection, session_id);
}

asio::awaitable<std::expected<RelationshipWrite, Error>>
write_relationship_in_tx(Connection& connection, core::Uuid session_id, core::Relationship from,
                         core::Relationship to, RelationshipCause cause,
                         core::AffinityTuning tuning) {
  return write_relationship(&connection, session_id, from, to, cause, tuning);
}

asio::awaitable<std::expected<bool, Error>> set_cold_war(Pool pool, core::Uuid session_id, bool on,
                                                         core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An early return past `begin` returns the connection inside the transaction: the pool closes
  // it and the server rolls the transaction back, as dropping sqlx's `Transaction` does.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto from = co_await relationship_for_update(&**connection, session_id);
  if (!from) {
    co_return std::unexpected(std::move(from.error()));
  }
  if (!*from || (*from)->cold_war() == on) {
    co_return false;
  }
  const core::Relationship to{
      .status = (*from)->status,
      .cold_war_since = on ? std::optional(now) : std::nullopt,
  };
  // The status stays, so this is no break-up and the tuning is not read.
  auto wrote = co_await write_relationship(&**connection, session_id, **from, to,
                                           RelationshipCause{RelationshipCause::Streak{}},
                                           core::AffinityTuning());
  if (!wrote) {
    co_return std::unexpected(std::move(wrote.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return wrote->wrote;
}

asio::awaitable<std::expected<std::optional<std::pair<core::Affinity, EventDeltas>>, Error>>
persist_activity_in_tx(Connection& connection, core::Uuid session_id, ActivityVerdict v,
                       core::AffinityTuning tuning) {
  return persist_activity(&connection, session_id, std::move(v), tuning);
}

asio::awaitable<std::expected<std::optional<EventDeltas>, Error>>
activity_event_deltas(Pool pool, core::Uuid session_id, core::Uuid activity_id) {
  using Columns = std::tuple<std::optional<core::Value>, std::optional<core::Value>,
                             std::optional<core::Value>>;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row = co_await query_as<Columns>(
                 "SELECT e.effective_deltas, e.effective_line_deltas, e.label_changes FROM "
                 "engine.companion_affinity_events e JOIN engine.companion_affinity a ON a.id = "
                 "e.affinity_id WHERE a.session_id = $1 AND e.event_type = 'activity' AND "
                 "e.context->>'activity_id' = $2::uuid::text LIMIT 1")
                 .bind(session_id)
                 .bind(activity_id)
                 .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return std::optional<EventDeltas>{};
  }
  const auto& [effective, lines, labels] = **row;
  co_return EventDeltas::from_columns(effective, lines, labels);
}

} // namespace eros::store::repo::affinity
