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

// The `PendingDeltas` a stored balance holds: `serde_json::from_value(..).ok()`, all-zero when it
// is absent or does not read.
core::PendingDeltas pending_of(const std::optional<core::Value>& stored) {
  if (!stored) {
    return core::PendingDeltas{};
  }
  try {
    return core::Json(*stored).get<core::PendingDeltas>();
  } catch (const core::Json::exception&) {
    return core::PendingDeltas{};
  }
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

// Upstream's `GradedWrite` with `Grading::Turn`, the one grading `persist_with_event` hands
// `write_graded`.
struct GradedTurn {
  core::AxisGrades grades;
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

// `write_graded` for one chat turn, on the row the caller locked: time decay, the grade
// pipeline, the row UPDATE, the event INSERT and the journal's label moves, all on `connection`;
// nothing here commits. The persisted state, and whether the chemistry label fell from the
// post-decay snapshot.
asio::awaitable<std::expected<PersistedAffinity, Error>> write_graded(Connection* connection,
                                                                      AffinityRow locked,
                                                                      GradedTurn w,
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
  const core::AffinityDeltas before{
      .warmth = current.warmth,
      .trust = current.trust,
      .intrigue = current.intrigue,
      .intimacy = current.intimacy,
      .patience = current.patience,
      .tension = current.tension,
  };

  const core::GradeTurnOutcome outcome =
      core::grade_turn(current, w.grades, w.rule_deltas, pending, w.boost, tuning);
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

  // Judge-owned levels: a value overwrites the stored level, none holds it.
  if (w.levels.warmth) {
    current.warmth_grade = std::clamp<std::int16_t>(*w.levels.warmth, 1, 3);
  }
  if (w.levels.patience) {
    current.patience_grade = std::clamp<std::int16_t>(*w.levels.patience, 1, 3);
  }
  current.refresh_endpoints(tuning);

  const std::optional<core::TurnLabelChanges> label_changes =
      core::diff_labels(before_affinity, current);
  const core::Value lines{
      {"bond", current.bond_score() - before_affinity.bond_score()},
      {"chemistry", current.chemistry_score() - before_affinity.chemistry_score()},
  };
  const core::AffinityDeltas effective{
      .warmth = current.warmth - before.warmth,
      .trust = current.trust - before.trust,
      .intrigue = current.intrigue - before.intrigue,
      .intimacy = current.intimacy - before.intimacy,
      .patience = current.patience - before.patience,
      .tension = current.tension - before.tension,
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

  std::optional<core::Value> label_json;
  if (label_changes) {
    label_json = to_value(*label_changes);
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
          .bind(to_value(effective))
          .bind(label_json)
          .bind(lines)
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

  // By label: tier 1 and tier -1 share one, so that move is no fall.
  const bool chem_fell = rank(current.chemistry_label()) < rank(before_affinity.chemistry_label());
  co_return PersistedAffinity{.affinity = std::move(current), .chem_fell = chem_fell};
}

// `relationship_for_update_in_tx`: the session's status and cold war, row-locked until the
// transaction ends; none without a row.
asio::awaitable<std::expected<std::optional<core::Relationship>, Error>>
relationship_for_update_in_tx(Connection* connection, core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto row = co_await query_as<std::tuple<std::string, std::optional<core::Timestamp>>>(
                 "SELECT relationship_status, cold_war_since FROM engine.companion_affinity "
                 "WHERE session_id = $1 FOR UPDATE")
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

// `write_relationship_in_tx` with `RelationshipCause::Streak`, the cause `set_cold_war` gives:
// the row moves from `from` to `to` and a `relationship` event records it, inside the caller's
// transaction. Whether it wrote. `set_cold_war` keeps the status, so upstream's accepted
// break-up branch (a breakable status to `ex`) is never taken here.
asio::awaitable<std::expected<bool, Error>> write_relationship_in_tx(Connection* connection,
                                                                     core::Uuid session_id,
                                                                     core::Relationship from,
                                                                     core::Relationship to) {
  if (from == to) {
    co_return false;
  }
  core::Value context{
      {"from", std::string(core::as_str(from.status))},
      {"to", std::string(core::as_str(to.status))},
  };
  if (from.cold_war() != to.cold_war()) {
    context["cold_war"] = to.cold_war() ? "entered" : "ended";
  }
  const std::optional<core::Uuid> user_message_id;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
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
    co_return false;
  }
  auto inserted = co_await query("INSERT INTO engine.companion_affinity_events (affinity_id, "
                                 "event_type, context, user_message_id) VALUES ($1, "
                                 "'relationship', $2, $3)")
                      .bind(**affinity_id)
                      .bind(context)
                      .bind(user_message_id)
                      .execute(*connection);
  if (!inserted) {
    co_return std::unexpected(std::move(inserted.error()));
  }
  co_return true;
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
                                       GradedTurn{
                                           .grades = grades,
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
  co_return std::move(*written);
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
  auto from = co_await relationship_for_update_in_tx(&**connection, session_id);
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
  auto wrote = co_await write_relationship_in_tx(&**connection, session_id, **from, to);
  if (!wrote) {
    co_return std::unexpected(std::move(wrote.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return *wrote;
}

} // namespace eros::store::repo::affinity
