// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `ScanStateRepo` (`scan_state.rs`): the relationship scanner's bookkeeping, one
// `engine.relationship_scan_state` row per persona instance.

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <vector>

namespace eros::store::repo::scan_state {

// Pending user turns at which a scan is due without waiting for idleness.
inline constexpr std::int32_t SCAN_K = 20;
// Pending user turns an idle relationship needs before the sweeper scans it.
inline constexpr std::int32_t FLUSH_MIN_TURNS = 3;
// Consecutive failed scans after which the failing span is skipped.
inline constexpr std::int32_t MAX_SCAN_FAILURES = 3;
// Consecutive failed arc rewrites after which the episode count is dropped.
inline constexpr std::int32_t MAX_ARC_FAILURES = 3;

// `ScanState`.
struct ScanState {
  core::Uuid instance_id;
  // Exclusive cursor on `chat_messages.sent_at`.
  core::Timestamp scanned_through_at;
  // The cursor the row was created with; it never moves. Rows up to it are the backfill's, rows
  // after it live scanning's.
  core::Timestamp live_from_at;
  // User rows after the cursor.
  std::int32_t pending_turns = 0;
  std::optional<core::Timestamp> last_turn_at;
  std::optional<core::Timestamp> last_scanned_at;
  std::int32_t scan_failures = 0;
  std::optional<core::Timestamp> claimed_at;
  // Last valid IANA time zone seen on a turn.
  std::optional<std::string> user_timezone;
  std::int32_t episodes_since_arc = 0;
  std::int32_t arc_failures = 0;
  // None until the backfill starts.
  std::optional<core::Timestamp> backfilled_through_at;

  bool operator==(const ScanState&) const = default;
};

std::expected<ScanState, Error> from_row(const Row& row, std::type_identity<ScanState> type);

// `BackfillRow`: one row of a backfill window.
struct BackfillRow {
  core::Timestamp sent_at;
  bool assistant = false;
  // The retired memory sweeper never stamped the row's session, or stamped it before this row was
  // said.
  bool unextracted = false;

  bool operator==(const BackfillRow&) const = default;
};

std::expected<BackfillRow, Error> from_row(const Row& row, std::type_identity<BackfillRow> type);

// `Bumped`: the new pending count, and whether this turn created the relationship's row.
struct Bumped {
  std::int32_t pending_turns = 0;
  bool created = false;

  bool operator==(const Bumped&) const = default;
};

// `bump`: count one user turn, creating the row on first use with its cursor at the instance's
// newest message older than `user_row_sent_at` (else one microsecond before it); restarts the idle
// window and, when given, replaces the stored time zone. None when the instance's owner is erased.
boost::asio::awaitable<std::expected<std::optional<Bumped>, Error>>
bump(Pool pool, core::Uuid instance_id, core::Timestamp user_row_sent_at,
     std::optional<std::string> user_timezone);

// A claim carries no token: `refresh_claim`, `finish_scan_ok`, `finish_scan_failed` and
// `set_backfilled_through` check only that the row is claimed, so a claim another worker took over
// once this one went stale is not told apart from the caller's own.

// `claim`: take the scan for one relationship. True only for the caller that sets `claimed_at`:
// at least `min_pending` pending turns, and no claim younger than `stale`.
boost::asio::awaitable<std::expected<bool, Error>>
claim(Pool pool, core::Uuid instance_id, std::chrono::seconds stale, std::int32_t min_pending);

// `claim_due`: claim up to `limit` relationships idle for `idle` with at least `FLUSH_MIN_TURNS`
// pending turns, the longest-waiting ones, returned in no particular order. Rows another sweeper
// has locked are skipped, not waited on.
boost::asio::awaitable<std::expected<std::vector<core::Uuid>, Error>>
claim_due(Pool pool, std::chrono::seconds idle, std::chrono::seconds stale, std::int64_t limit);

// `refresh_claim`: restart the staleness clock of a claim the caller holds. False when the row is
// gone or the claim was released: there is nothing left to scan.
boost::asio::awaitable<std::expected<bool, Error>> refresh_claim(Pool pool, core::Uuid instance_id);

// `finish_scan_ok`: move the cursor to `cursor_to` (never back), take `covered_user_rows` off the
// pending count and release the claim. False when the row is gone or unclaimed, and nothing
// changed.
boost::asio::awaitable<std::expected<bool, Error>> finish_scan_ok(Pool pool, core::Uuid instance_id,
                                                                  core::Timestamp cursor_to,
                                                                  std::int32_t covered_user_rows);

// `finish_scan_failed`: release the claim and restart the idle window; cursor and pending count
// stay. The failure that reaches `MAX_SCAN_FAILURES` gives up on the span instead: it applies what
// `finish_scan_ok` would and resets the streak. An unclaimed row is left alone.
boost::asio::awaitable<std::expected<void, Error>>
finish_scan_failed(Pool pool, core::Uuid instance_id, core::Timestamp cursor_to,
                   std::int32_t covered_user_rows);

// `bump_episodes`: one more episode awaits folding into the arc; the new `episodes_since_arc`, or 0
// when the row is gone.
boost::asio::awaitable<std::expected<std::int32_t, Error>> bump_episodes(Pool pool,
                                                                         core::Uuid instance_id);

// `reserve_fold`: an arc rewrite is starting, so the episode count restarts; the failure streak
// stays.
boost::asio::awaitable<std::expected<void, Error>> reserve_fold(Pool pool, core::Uuid instance_id);

// `fold_episodes`: the arc absorbed the pending episodes, so both arc counters restart.
boost::asio::awaitable<std::expected<void, Error>> fold_episodes(Pool pool, core::Uuid instance_id);

// `arc_failed`: an arc rewrite failed; the failure count this call registered. At
// `MAX_ARC_FAILURES` the episode count is dropped and the streak reset. 0 only when the row is
// gone.
boost::asio::awaitable<std::expected<std::int32_t, Error>> arc_failed(Pool pool,
                                                                      core::Uuid instance_id);

// `load`.
boost::asio::awaitable<std::expected<std::optional<ScanState>, Error>> load(Pool pool,
                                                                            core::Uuid instance_id);

// `claim_for_backfill`: as `claim`, with no pending turns needed.
boost::asio::awaitable<std::expected<bool, Error>>
claim_for_backfill(Pool pool, core::Uuid instance_id, std::chrono::seconds stale);

// `release_claim`: release a claim without settling anything.
boost::asio::awaitable<std::expected<void, Error>> release_claim(Pool pool, core::Uuid instance_id);

// `ensure_for_backfill`: open the scan state of a relationship that has history but no row, its
// cursor at its newest row. True when this call created it; false when one exists, the
// relationship has no rows, or its owner is erased.
boost::asio::awaitable<std::expected<bool, Error>> ensure_for_backfill(Pool pool,
                                                                       core::Uuid instance_id);

// `instances_with_history`: relationships with at least `min_rows` rows left for the backfill, and
// that count, most rows first; at most `limit` of them, all without one, and only `only` when
// given.
boost::asio::awaitable<std::expected<std::vector<std::tuple<core::Uuid, std::int64_t>>, Error>>
instances_with_history(Pool pool, std::int64_t min_rows, std::optional<std::int64_t> limit,
                       std::optional<core::Uuid> only, bool include_voice);

// `backfill_window`: the rows the backfill has left for one relationship, in the order a scan
// reads them.
boost::asio::awaitable<std::expected<std::vector<BackfillRow>, Error>>
backfill_window(Pool pool, core::Uuid instance_id, bool include_voice);

// `set_backfilled_through`: record how far the backfill has read. False when the row is gone or
// unclaimed, and nothing changed.
boost::asio::awaitable<std::expected<bool, Error>>
set_backfilled_through(Pool pool, core::Uuid instance_id, core::Timestamp at);

} // namespace eros::store::repo::scan_state
