// SPDX-License-Identifier: MIT
#include "eros/store/repo/scan_state.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::scan_state {

namespace {

namespace asio = boost::asio;

constexpr std::string_view COLUMNS =
    "instance_id, scanned_through_at, live_from_at, pending_turns, last_turn_at, last_scanned_at, "
    "scan_failures, claimed_at, user_timezone, episodes_since_arc, arc_failures, "
    "backfilled_through_at";

// The rows a scan reads (live text and voice sessions, voice only while `$1`, user and assistant
// rows) that the backfill has not covered: after `backfilled_through_at`, up to `live_from_at`. A
// relationship without a state row has its whole history here, unless its owner is erased.
constexpr std::string_view BACKFILL_ROWS =
    "FROM engine.chat_messages m JOIN engine.chat_sessions s ON s.id = m.session_id LEFT JOIN "
    "engine.relationship_scan_state st ON st.instance_id = s.instance_id WHERE s.instance_id IS "
    "NOT NULL AND NOT s.archived AND NOT EXISTS (SELECT 1 FROM engine.user_erasures e WHERE "
    "e.user_id = s.user_id) AND s.channel IN ('text', 'voice') AND ($1 OR s.channel = 'text') AND "
    "m.role IN ('user', 'assistant') AND (m.channel IS NULL OR m.channel = 'voice') AND m.sent_at "
    "> COALESCE(st.backfilled_through_at, '-infinity') AND m.sent_at <= COALESCE(st.live_from_at, "
    "'infinity')";

} // namespace

std::expected<ScanState, Error> from_row(const Row& row, std::type_identity<ScanState> /*type*/) {
  RowReader r{row};
  return r.finish(ScanState{
      .instance_id = r.get<core::Uuid>("instance_id"),
      .scanned_through_at = r.get<core::Timestamp>("scanned_through_at"),
      .live_from_at = r.get<core::Timestamp>("live_from_at"),
      .pending_turns = r.get<std::int32_t>("pending_turns"),
      .last_turn_at = r.get<std::optional<core::Timestamp>>("last_turn_at"),
      .last_scanned_at = r.get<std::optional<core::Timestamp>>("last_scanned_at"),
      .scan_failures = r.get<std::int32_t>("scan_failures"),
      .claimed_at = r.get<std::optional<core::Timestamp>>("claimed_at"),
      .user_timezone = r.get<std::optional<std::string>>("user_timezone"),
      .episodes_since_arc = r.get<std::int32_t>("episodes_since_arc"),
      .arc_failures = r.get<std::int32_t>("arc_failures"),
      .backfilled_through_at = r.get<std::optional<core::Timestamp>>("backfilled_through_at"),
  });
}

std::expected<BackfillRow, Error> from_row(const Row& row,
                                           std::type_identity<BackfillRow> /*type*/) {
  RowReader r{row};
  return r.finish(BackfillRow{
      .sent_at = r.get<core::Timestamp>("sent_at"),
      .assistant = r.get<bool>("assistant"),
      .unextracted = r.get<bool>("unextracted"),
  });
}

asio::awaitable<std::expected<std::optional<Bumped>, Error>>
bump(Pool pool, core::Uuid instance_id, core::Timestamp user_row_sent_at,
     std::optional<std::string> user_timezone) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto bumped =
      co_await query_as<std::tuple<std::int32_t, bool>>(
          "INSERT INTO engine.relationship_scan_state (instance_id, scanned_through_at, "
          "live_from_at, pending_turns, last_turn_at, user_timezone) SELECT $1, c.at, c.at, 1, "
          "now(), $3::text FROM (SELECT COALESCE( (SELECT max(m.sent_at) FROM "
          "engine.chat_messages m JOIN engine.chat_sessions s ON s.id = m.session_id WHERE "
          "s.instance_id = $1 AND m.sent_at < $2::timestamptz), $2::timestamptz - interval '1 "
          "microsecond') AS at) c WHERE NOT EXISTS (SELECT 1 FROM engine.user_erasures e JOIN "
          "engine.persona_instances i ON i.owner_uid = e.user_id WHERE i.id = $1) ON CONFLICT "
          "(instance_id) DO UPDATE SET pending_turns = relationship_scan_state.pending_turns + "
          "1, last_turn_at  = now(), user_timezone = COALESCE(EXCLUDED.user_timezone, "
          "relationship_scan_state.user_timezone) RETURNING pending_turns, (xmax = 0) AS "
          "created")
          .bind(instance_id)
          .bind(user_row_sent_at)
          .bind(user_timezone)
          .fetch_optional(**connection);
  if (!bumped) {
    co_return std::unexpected(std::move(bumped.error()));
  }
  if (!*bumped) {
    co_return std::optional<Bumped>{};
  }
  const auto [pending_turns, created] = **bumped;
  co_return std::optional<Bumped>{Bumped{.pending_turns = pending_turns, .created = created}};
}

asio::awaitable<std::expected<bool, Error>>
claim(Pool pool, core::Uuid instance_id, std::chrono::seconds stale, std::int32_t min_pending) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto found = co_await query_scalar<core::Uuid>(
                   "UPDATE engine.relationship_scan_state SET claimed_at = now() WHERE instance_id "
                   "= $1 AND pending_turns >= $3 AND (claimed_at IS NULL OR claimed_at < now() - "
                   "make_interval(secs => $2::float8)) RETURNING instance_id")
                   .bind(instance_id)
                   .bind(std::int64_t{stale.count()})
                   .bind(min_pending)
                   .fetch_optional(**connection);
  if (!found) {
    co_return std::unexpected(std::move(found.error()));
  }
  co_return found->has_value();
}

asio::awaitable<std::expected<std::vector<core::Uuid>, Error>>
claim_due(Pool pool, std::chrono::seconds idle, std::chrono::seconds stale, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<core::Uuid>(
      "UPDATE engine.relationship_scan_state SET claimed_at = now() WHERE instance_id IN ( SELECT "
      "instance_id FROM engine.relationship_scan_state WHERE pending_turns >= $4 AND last_turn_at "
      "< now() - make_interval(secs => $1::float8) AND (claimed_at IS NULL OR claimed_at < now() - "
      "make_interval(secs => $2::float8)) ORDER BY last_turn_at LIMIT $3 FOR UPDATE SKIP LOCKED) "
      "RETURNING instance_id")
      .bind(std::int64_t{idle.count()})
      .bind(std::int64_t{stale.count()})
      .bind(limit)
      .bind(FLUSH_MIN_TURNS)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<bool, Error>> refresh_claim(Pool pool, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto found = co_await query_scalar<core::Uuid>(
                   "UPDATE engine.relationship_scan_state SET claimed_at = now() WHERE instance_id "
                   "= $1 AND claimed_at IS NOT NULL RETURNING instance_id")
                   .bind(instance_id)
                   .fetch_optional(**connection);
  if (!found) {
    co_return std::unexpected(std::move(found.error()));
  }
  co_return found->has_value();
}

asio::awaitable<std::expected<bool, Error>> finish_scan_ok(Pool pool, core::Uuid instance_id,
                                                           core::Timestamp cursor_to,
                                                           std::int32_t covered_user_rows) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto found = co_await query_scalar<core::Uuid>(
                   "UPDATE engine.relationship_scan_state SET scanned_through_at = "
                   "GREATEST(scanned_through_at, $2), pending_turns = GREATEST(pending_turns - $3, "
                   "0), last_scanned_at = now(), scan_failures = 0, claimed_at = NULL WHERE "
                   "instance_id = $1 AND claimed_at IS NOT NULL RETURNING instance_id")
                   .bind(instance_id)
                   .bind(cursor_to)
                   .bind(covered_user_rows)
                   .fetch_optional(**connection);
  if (!found) {
    co_return std::unexpected(std::move(found.error()));
  }
  co_return found->has_value();
}

asio::awaitable<std::expected<void, Error>> finish_scan_failed(Pool pool, core::Uuid instance_id,
                                                               core::Timestamp cursor_to,
                                                               std::int32_t covered_user_rows) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done = co_await query(
                  "UPDATE engine.relationship_scan_state SET scanned_through_at = CASE WHEN "
                  "scan_failures + 1 >= $4 THEN GREATEST(scanned_through_at, $2) ELSE "
                  "scanned_through_at END, pending_turns = CASE WHEN scan_failures + 1 >= $4 THEN "
                  "GREATEST(pending_turns - $3, 0) ELSE pending_turns END, last_scanned_at = CASE "
                  "WHEN scan_failures + 1 >= $4 THEN now() ELSE last_scanned_at END, last_turn_at "
                  "= CASE WHEN scan_failures + 1 >= $4 THEN last_turn_at ELSE now() END, "
                  "scan_failures = CASE WHEN scan_failures + 1 >= $4 THEN 0 ELSE scan_failures + 1 "
                  "END, claimed_at = NULL WHERE instance_id = $1 AND claimed_at IS NOT NULL")
                  .bind(instance_id)
                  .bind(cursor_to)
                  .bind(covered_user_rows)
                  .bind(MAX_SCAN_FAILURES)
                  .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<std::int32_t, Error>> bump_episodes(Pool pool,
                                                                  core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto found = co_await query_scalar<std::int32_t>(
                   "UPDATE engine.relationship_scan_state SET episodes_since_arc = "
                   "episodes_since_arc + 1 WHERE instance_id = $1 RETURNING episodes_since_arc")
                   .bind(instance_id)
                   .fetch_optional(**connection);
  if (!found) {
    co_return std::unexpected(std::move(found.error()));
  }
  co_return found->value_or(0);
}

asio::awaitable<std::expected<void, Error>> reserve_fold(Pool pool, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done =
      co_await query(
          "UPDATE engine.relationship_scan_state SET episodes_since_arc = 0 WHERE instance_id = $1")
          .bind(instance_id)
          .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<void, Error>> fold_episodes(Pool pool, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done = co_await query("UPDATE engine.relationship_scan_state SET episodes_since_arc = 0, "
                             "arc_failures = 0 WHERE instance_id = $1")
                  .bind(instance_id)
                  .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<std::int32_t, Error>> arc_failed(Pool pool, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto found = co_await query_scalar<std::int32_t>(
                   "UPDATE engine.relationship_scan_state SET episodes_since_arc = CASE WHEN "
                   "arc_failures + 1 >= $2 THEN 0 ELSE episodes_since_arc END, arc_failures = CASE "
                   "WHEN arc_failures + 1 >= $2 THEN 0 ELSE arc_failures + 1 END WHERE instance_id "
                   "= $1 RETURNING CASE WHEN arc_failures = 0 THEN $2 ELSE arc_failures END")
                   .bind(instance_id)
                   .bind(MAX_ARC_FAILURES)
                   .fetch_optional(**connection);
  if (!found) {
    co_return std::unexpected(std::move(found.error()));
  }
  co_return found->value_or(0);
}

asio::awaitable<std::expected<std::optional<ScanState>, Error>> load(Pool pool,
                                                                     core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ScanState>(
      std::format("SELECT {} FROM engine.relationship_scan_state WHERE instance_id = $1", COLUMNS))
      .bind(instance_id)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<bool, Error>> claim_for_backfill(Pool pool, core::Uuid instance_id,
                                                               std::chrono::seconds stale) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto found = co_await query_scalar<core::Uuid>(
                   "UPDATE engine.relationship_scan_state SET claimed_at = now() WHERE instance_id "
                   "= $1 AND (claimed_at IS NULL OR claimed_at < now() - make_interval(secs => "
                   "$2::float8)) RETURNING instance_id")
                   .bind(instance_id)
                   .bind(std::int64_t{stale.count()})
                   .fetch_optional(**connection);
  if (!found) {
    co_return std::unexpected(std::move(found.error()));
  }
  co_return found->has_value();
}

asio::awaitable<std::expected<void, Error>> release_claim(Pool pool, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done =
      co_await query(
          "UPDATE engine.relationship_scan_state SET claimed_at = NULL WHERE instance_id = $1")
          .bind(instance_id)
          .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<bool, Error>> ensure_for_backfill(Pool pool, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto found =
      co_await query_scalar<core::Uuid>(
          "INSERT INTO engine.relationship_scan_state (instance_id, scanned_through_at, "
          "live_from_at) SELECT $1, max(m.sent_at), max(m.sent_at) FROM engine.chat_messages m "
          "JOIN engine.chat_sessions s ON s.id = m.session_id WHERE s.instance_id = $1 AND NOT "
          "s.archived AND NOT EXISTS (SELECT 1 FROM engine.user_erasures e WHERE e.user_id = "
          "s.user_id) AND s.channel IN ('text', 'voice') AND m.role IN ('user', 'assistant') AND "
          "(m.channel IS NULL OR m.channel = 'voice') HAVING max(m.sent_at) IS NOT NULL ON "
          "CONFLICT (instance_id) DO NOTHING RETURNING instance_id")
          .bind(instance_id)
          .fetch_optional(**connection);
  if (!found) {
    co_return std::unexpected(std::move(found.error()));
  }
  co_return found->has_value();
}

asio::awaitable<std::expected<std::vector<std::tuple<core::Uuid, std::int64_t>>, Error>>
instances_with_history(Pool pool, std::int64_t min_rows, std::optional<std::int64_t> limit,
                       std::optional<core::Uuid> only, bool include_voice) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<std::tuple<core::Uuid, std::int64_t>>(
      std::format(
          "SELECT s.instance_id, count(*) {} AND ($2::uuid IS NULL OR s.instance_id = $2) GROUP BY "
          "s.instance_id HAVING count(*) >= $3 ORDER BY count(*) DESC, s.instance_id LIMIT $4",
          BACKFILL_ROWS))
      .bind(include_voice)
      .bind(only)
      .bind(min_rows)
      .bind(limit)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::vector<BackfillRow>, Error>>
backfill_window(Pool pool, core::Uuid instance_id, bool include_voice) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<BackfillRow>(
      std::format("SELECT m.sent_at, m.role = 'assistant' AS assistant, (s.classified_at IS NULL "
                  "OR s.classified_at < m.sent_at) AS unextracted {} AND s.instance_id = $2 ORDER "
                  "BY m.sent_at, m.id",
                  BACKFILL_ROWS))
      .bind(include_voice)
      .bind(instance_id)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<bool, Error>>
set_backfilled_through(Pool pool, core::Uuid instance_id, core::Timestamp at) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto found = co_await query_scalar<core::Uuid>(
                   "UPDATE engine.relationship_scan_state SET backfilled_through_at = $2 WHERE "
                   "instance_id = $1 AND claimed_at IS NOT NULL RETURNING instance_id")
                   .bind(instance_id)
                   .bind(at)
                   .fetch_optional(**connection);
  if (!found) {
    co_return std::unexpected(std::move(found.error()));
  }
  co_return found->has_value();
}

} // namespace eros::store::repo::scan_state
