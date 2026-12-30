// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `AffinityRepo` (`affinity.rs`): the `companion_affinity` row of a session and the
// events that record each graded turn. The grade pipeline itself is `core::grade_turn`; this
// module reads, locks and writes. The generated `bond` and `chemistry` columns are never written,
// and the tier columns are written, never read.

#include "eros/core/affinity.hpp"
#include "eros/core/affinity_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <type_traits>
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

// `load`: the session's row, if it has one.
boost::asio::awaitable<std::expected<std::optional<core::Affinity>, Error>>
load(Pool pool, core::Uuid session_id);

// `load_or_create`: the session's row, or a new one with the column defaults; a concurrent first
// call reads back the winner's row.
boost::asio::awaitable<std::expected<core::Affinity, Error>>
load_or_create(Pool pool, core::Uuid session_id, core::Uuid user_id, core::Uuid instance_id);

// `load_or_create_if_live`: `load_or_create` while the session is live, checked and written in
// one transaction holding the session row; none, and nothing created, when it is not.
boost::asio::awaitable<std::expected<std::optional<core::Affinity>, Error>>
load_or_create_if_live(Pool pool, core::Uuid session_id, core::Uuid user_id,
                       core::Uuid instance_id);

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

// What `persist_with_event` leaves: upstream writes the persisted state back into the caller's
// `&mut Affinity` and returns `chem_fell`.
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

// `set_cold_war`: start (`on`, at `now`) or end the session's cold war in its own transaction,
// with a `relationship` event; the status stays. True when it wrote; false when the flag already
// matched or the session has no row.
boost::asio::awaitable<std::expected<bool, Error>> set_cold_war(Pool pool, core::Uuid session_id,
                                                                bool on, core::Timestamp now);

} // namespace eros::store::repo::affinity
