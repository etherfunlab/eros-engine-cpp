// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `AffinityRepo` (`affinity.rs`): the `companion_affinity` row of a session and the
// events that record each graded turn. The grade pipeline itself is `core::grade_turn`; this
// module reads, locks and writes. The generated `bond` and `chemistry` columns are never written,
// and the tier columns are written, never read.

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

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace eros::store::repo::affinity {

// `AffinityRow`: the row read by column name; `bond`, `chemistry` and the tier columns are not
// fields.
struct AffinityRow {
  core::Uuid id;
  core::Uuid session_id;
  core::Uuid user_id;
  core::Uuid instance_id;
  double warmth = 0.0;
  double trust = 0.0;
  double intrigue = 0.0;
  double intimacy = 0.0;
  double patience = 0.0;
  double tension = 0.0;
  std::int16_t warmth_grade = 0;
  std::int16_t patience_grade = 0;
  std::int32_t ghost_streak = 0;
  std::optional<core::Timestamp> last_ghost_at;
  std::int32_t total_ghosts = 0;
  std::optional<std::string> feeling_clause;
  std::optional<core::Timestamp> feeling_clause_at;
  // The threshold gate's balance; none reads as all-zero.
  std::optional<core::Value> pending_deltas;
  // A wire key of `RelationshipStatus`.
  std::string relationship_status;
  std::optional<core::Timestamp> cold_war_since;
  core::Timestamp created_at;
  core::Timestamp updated_at;

  // `into_domain`. A `relationship_status` that is no status throws `std::logic_error`, where
  // upstream's `expect` panics.
  [[nodiscard]] core::Affinity into_domain() const;

  bool operator==(const AffinityRow&) const = default;
};

std::expected<AffinityRow, Error> from_row(const Row& row, std::type_identity<AffinityRow> type);

// `to_domain(row)`: `row.into_domain()`.
core::Affinity to_domain(const AffinityRow& row);

// `JudgedEndpoints`: the `warmth` and `patience` one judged turn committed, and the judge's own
// patience level (2 for a turn whose snapshot did not carry it).
struct JudgedEndpoints {
  double warmth = 0.0;
  double patience = 0.0;
  std::int16_t patience_grade = 0;

  bool operator==(const JudgedEndpoints&) const = default;
};

// `UserAffinity`: one entry of a user's affinity list. No `genome_id` for a BYOC relationship.
struct UserAffinity {
  core::Affinity affinity;
  std::optional<core::Uuid> genome_id;

  bool operator==(const UserAffinity&) const = default;
};

// `AffinityEventRow`: one event of a session, read by column name. `id` is the unique key;
// `created_at` can tie.
struct AffinityEventRow {
  core::Uuid id;
  std::string event_type;
  // Raw, before decay.
  core::Value deltas;
  // What was committed.
  std::optional<core::Value> effective_deltas;
  // The tiers the event moved; none when none moved.
  std::optional<core::Value> label_changes;
  std::optional<core::Value> effective_line_deltas;
  std::optional<core::Value> state_before;
  std::optional<core::Value> state_after;
  // The user message that drove the turn.
  std::optional<core::Uuid> user_message_id;
  core::Timestamp created_at;

  bool operator==(const AffinityEventRow&) const = default;
};

std::expected<AffinityEventRow, Error> from_row(const Row& row,
                                                std::type_identity<AffinityEventRow> type);

// `LineDeltas`: one event's exact per-line delta, the `effective_line_deltas` column.
struct LineDeltas {
  double bond = 0.0;
  double chemistry = 0.0;

  bool operator==(const LineDeltas&) const = default;
};

void to_json(core::Json& j, const LineDeltas& value);
void from_json(const core::Json& j, LineDeltas& value);

// `EventDeltas`: what one event committed: its six-axis effective deltas, the exact per-line
// deltas, and the tiers it moved.
struct EventDeltas {
  core::AffinityDeltas effective;
  LineDeltas lines;
  std::optional<core::TurnLabelChanges> label_changes;

  // From an event's three columns. None when either of the first two is missing or unreadable; an
  // unreadable `label_changes` reads as no tier moved.
  static std::optional<EventDeltas> from_columns(const std::optional<core::Value>& effective,
                                                 const std::optional<core::Value>& lines,
                                                 const std::optional<core::Value>& label_changes);

  bool operator==(const EventDeltas&) const = default;
};

// `RelationshipCause`: what moved a relationship, as the `relationship` event records it.
struct RelationshipCause {
  // Her life choice, answered by the user: the event's `context.choice_id`.
  struct Choice {
    core::Uuid choice_id;
  };
  // The user's own ask, judged on this message: the event's `user_message_id`.
  struct UserMessage {
    core::Uuid message_id;
  };
  // The judged-turn streak: nothing to point at.
  struct Streak {};

  std::variant<Streak, Choice, UserMessage> value;
};

// `RelationshipWrite`: what `write_relationship_in_tx` did.
struct RelationshipWrite {
  // Whether the row and its `relationship` event were written.
  bool wrote = false;
  // Whether an accepted break-up carried the felt chemistry tier down.
  bool chem_fell = false;

  bool operator==(const RelationshipWrite&) const = default;
};

// `ActivityVerdict`: a date's one verdict, as settlement hands it to `persist_activity_in_tx`.
struct ActivityVerdict {
  core::Uuid activity_id;
  core::AxisGrades grades;
  // The judge's absolute endpoint reads; a missing one holds the stored level.
  core::EndpointLevelReads levels;
  // How many turns the verdict is worth (`AffinityTuning::activity_weight`).
  double weight = 0.0;
  // The date's substantive turns, recorded beside `weight`.
  std::int64_t turns = 0;
  std::string reason;
  // Demo boost on positive grades; 1.0 is none.
  double boost = 1.0;
  // The cold-war scale on positive line deltas; 1.0 is none.
  double growth_scale = 1.0;
  std::optional<std::string> generation_id;
  std::optional<core::Value> llm_attempts;
  std::optional<core::Value> gateway_errors;
  // Dates the `tier_reached` rows the settlement writes; UTC without one.
  std::optional<core::tz::Zone> journal_tz;
};

// `load`: the session's row, if it has one.
boost::asio::awaitable<std::expected<std::optional<core::Affinity>, Error>>
load(Pool pool, core::Uuid session_id);

// `load_latest_for_pair`: the freshest row of a user and persona instance across all sessions;
// never creates one.
boost::asio::awaitable<std::expected<std::optional<core::Affinity>, Error>>
load_latest_for_pair(Pool pool, core::Uuid user_id, core::Uuid instance_id);

// `list_for_user`: one page of a user's rows, newest-updated first. `after` is the
// `(updated_at, session_id)` of the last row the caller has. The values are as written: the caller
// applies the time decay.
boost::asio::awaitable<std::expected<std::vector<UserAffinity>, Error>>
list_for_user(Pool pool, core::Uuid user_id,
              std::optional<std::pair<core::Timestamp, core::Uuid>> after, std::int64_t limit);

// `load_or_create`: the session's row, or a new one with the column defaults; a concurrent first
// call reads back the winner's row.
boost::asio::awaitable<std::expected<core::Affinity, Error>>
load_or_create(Pool pool, core::Uuid session_id, core::Uuid user_id, core::Uuid instance_id);

// `load_or_create_if_live`: `load_or_create` while the session is live, checked and written in
// one transaction holding the session row; none, and nothing created, when it is not.
boost::asio::awaitable<std::expected<std::optional<core::Affinity>, Error>>
load_or_create_if_live(Pool pool, core::Uuid session_id, core::Uuid user_id,
                       core::Uuid instance_id);

// `list_events`: the session's events, newest first, of `event_type` alone when it is given.
boost::asio::awaitable<std::expected<std::vector<AffinityEventRow>, Error>>
list_events(Pool pool, core::Uuid session_id, std::int64_t limit, std::int64_t offset,
            std::optional<std::string> event_type);

// `latest_turn_event`: the session's newest `message`, `gift`, `proactive` or `ghost` event.
boost::asio::awaitable<std::expected<std::optional<AffinityEventRow>, Error>>
latest_turn_event(Pool pool, core::Uuid session_id);

// `last_judged_endpoints`: the newest `limit` judged turns of the session written strictly after
// `since`, newest first.
boost::asio::awaitable<std::expected<std::vector<JudgedEndpoints>, Error>>
last_judged_endpoints(Pool pool, core::Uuid session_id, std::optional<core::Timestamp> since,
                      std::int64_t limit);

// `latest_status_change`: when the session's status last changed; none when it never moved.
boost::asio::awaitable<std::expected<std::optional<core::Timestamp>, Error>>
latest_status_change(Pool pool, core::Uuid session_id);

// `recent_emotional_reasons`: the newest `limit` non-blank `affinity_reason`s of the session's
// `message` and `gift` events written before `before_message_id` was sent, newest first.
boost::asio::awaitable<std::expected<std::vector<std::string>, Error>>
recent_emotional_reasons(Pool pool, core::Uuid session_id, core::Uuid before_message_id,
                         std::int64_t limit);

// `recent_reasons`: the newest `limit` non-blank `affinity_reason`s of the session's `message` and
// `gift` events, newest first, the turn that has just been written included.
boost::asio::awaitable<std::expected<std::vector<std::string>, Error>>
recent_reasons(Pool pool, core::Uuid session_id, std::int64_t limit);

// `set_feeling_clause`: overwrite the session's clause unless a newer state's is stored.
boost::asio::awaitable<std::expected<void, Error>>
set_feeling_clause(Pool pool, core::Uuid session_id, std::string clause, core::Timestamp as_of);

// What `persist_with_event` leaves, where upstream writes the persisted state back into the
// caller's `&mut Affinity` and returns `chem_fell`, and the pair a life choice's drop returns.
struct PersistedAffinity {
  core::Affinity affinity;
  // Whether the write left the chemistry tier below where the post-decay snapshot had it.
  bool chem_fell = false;
};

// `persist_with_event`: one judge verdict through `core::grade_turn` on the row locked `FOR
// UPDATE` by `affinity.id`, the row updated, the event inserted and the journal's label moves
// written, in one transaction. `levels` overwrite the stored judge levels where set; each line of
// `tier_drop` lands one tier below its pre-turn position; `growth_scale` multiplies each positive
// committed line delta; `journal_tz` dates the `tier_reached` rows (UTC without one).
boost::asio::awaitable<std::expected<PersistedAffinity, Error>> persist_with_event(
    Pool pool, core::Affinity affinity, core::AxisGrades grades, core::AffinityDeltas rule_deltas,
    double boost, core::AffinityTuning tuning, std::string event_type, core::Value context,
    std::optional<std::string> generation_id, core::EndpointLevelReads levels,
    std::optional<core::Value> llm_attempts, std::optional<core::Value> gateway_errors,
    std::optional<core::Uuid> user_message_id, std::vector<core::AffinityLine> tier_drop,
    double growth_scale, std::optional<core::tz::Zone> journal_tz);

// `record_ghost`: count one ghost on the row locked `FOR UPDATE` by `affinity.id` and stamp
// `last_ghost_at`, with a `ghost` event that moves no axis, in one transaction. Upstream writes
// the persisted state back into the caller's `&mut Affinity`; here it is the result.
boost::asio::awaitable<std::expected<core::Affinity, Error>>
record_ghost(Pool pool, core::Affinity affinity, std::optional<core::Uuid> user_message_id);

// `persist_life_choice_drop_in_tx`: each of `lines` drops one tier and its threshold-gate balance
// is cleared, on the session's row locked `FOR UPDATE`, with a `life_choice` event whose context
// carries `resolution` (`accept` or `decline`) and `choice_id`. The post-drop state, and whether
// the chemistry label fell from the post-decay snapshot. Inside the caller's transaction, which it
// neither begins nor commits; the connection must outlive the returned operation.
boost::asio::awaitable<std::expected<PersistedAffinity, Error>>
persist_life_choice_drop_in_tx(Connection& connection, core::Uuid session_id, core::Uuid choice_id,
                               std::string resolution, std::vector<core::AffinityLine> lines,
                               core::AffinityTuning tuning);

// `persist_life_choice_drop`: `persist_life_choice_drop_in_tx` in its own transaction.
boost::asio::awaitable<std::expected<PersistedAffinity, Error>>
persist_life_choice_drop(Pool pool, core::Uuid session_id, core::Uuid choice_id,
                         std::string resolution, std::vector<core::AffinityLine> lines,
                         core::AffinityTuning tuning);

// `relationship_for_update_in_tx`: the session's status and cold war, its row locked until the
// caller's transaction ends; none without a row. The connection must outlive the returned
// operation.
boost::asio::awaitable<std::expected<std::optional<core::Relationship>, Error>>
relationship_for_update_in_tx(Connection& connection, core::Uuid session_id);

// `write_relationship_in_tx`: move the session's relationship from `from` to `to` and write the
// `relationship` event that records it, inside the caller's transaction, which holds the row's
// lock. Nothing is written when the two are equal or the session has no row. The decay clock stays
// where it is, but for a move from a breakable status to `ex`: that is an accepted break-up, which
// costs chemistry in the same write. The connection must outlive the returned operation.
boost::asio::awaitable<std::expected<RelationshipWrite, Error>>
write_relationship_in_tx(Connection& connection, core::Uuid session_id, core::Relationship from,
                         core::Relationship to, RelationshipCause cause,
                         core::AffinityTuning tuning);

// `set_cold_war`: start (`on`, at `now`) or end the session's cold war in its own transaction,
// with a `relationship` event; the status stays. True when it wrote; false when the flag already
// matched or the session has no row.
boost::asio::awaitable<std::expected<bool, Error>> set_cold_war(Pool pool, core::Uuid session_id,
                                                                bool on, core::Timestamp now);

// `persist_activity_in_tx`: fold a date's one verdict into the parent session's row, locked `FOR
// UPDATE`, through the same write as `persist_with_event`: `weight` turns' worth, no rule nudges,
// each line held to a one-tier shift. One `activity` event records it. The state after and what
// the event committed; none when the session has no row. Inside the caller's transaction, which it
// neither begins nor commits; the connection must outlive the returned operation.
boost::asio::awaitable<std::expected<std::optional<std::pair<core::Affinity, EventDeltas>>, Error>>
persist_activity_in_tx(Connection& connection, core::Uuid session_id, ActivityVerdict v,
                       core::AffinityTuning tuning);

// `activity_event_deltas`: what a settled date's event committed; none when there is no such
// event.
boost::asio::awaitable<std::expected<std::optional<EventDeltas>, Error>>
activity_event_deltas(Pool pool, core::Uuid session_id, core::Uuid activity_id);

} // namespace eros::store::repo::affinity
