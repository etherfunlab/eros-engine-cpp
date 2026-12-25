// SPDX-License-Identifier: MIT
#include "eros/store/repo/session_archive.hpp"

#include "eros/core/events.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace eros::store::repo::session_archive {

namespace {

namespace asio = boost::asio;

// A live session: known, not archived, and its owner not erased.
constexpr std::string_view LIVE_SESSION =
    "FROM engine.chat_sessions s WHERE s.id = $1 AND NOT s.archived AND NOT EXISTS (SELECT 1 "
    "FROM engine.user_erasures e WHERE e.user_id = s.user_id)";

asio::awaitable<std::expected<bool, Error>> lock(Connection* connection, core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto live =
      co_await query_scalar<std::int32_t>(std::format("SELECT 1 {} FOR SHARE OF s", LIVE_SESSION))
          .bind(session_id)
          .fetch_optional(*connection);
  if (!live) {
    co_return std::unexpected(std::move(live.error()));
  }
  co_return live->has_value();
}

} // namespace

asio::awaitable<std::expected<bool, Error>> lock_live_session(Connection& connection,
                                                              core::Uuid session_id) {
  return lock(&connection, session_id);
}

asio::awaitable<std::expected<bool, Error>> is_live(Pool pool, core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<bool>(std::format("SELECT EXISTS (SELECT 1 {})", LIVE_SESSION))
      .bind(session_id)
      .fetch_one(**connection);
}

asio::awaitable<std::expected<std::uint64_t, Error>>
archive_relationship(Pool pool, core::Uuid user_id, core::Uuid instance_id) {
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
  auto archived = co_await query("UPDATE engine.chat_sessions SET archived = true WHERE user_id = "
                                 "$1 AND instance_id = $2 AND NOT archived")
                      .bind(user_id)
                      .bind(instance_id)
                      .execute(**connection);
  if (!archived) {
    co_return std::unexpected(std::move(archived.error()));
  }
  // A date's sub-session can be committed while the statement above waits on its parent's row, and
  // that statement's older snapshot never sees it. This one takes a new snapshot and archives the
  // sub-sessions of archived parents the first missed.
  auto sub_sessions =
      co_await query(
          "UPDATE engine.chat_sessions s SET archived = true FROM engine.activities a JOIN "
          "engine.chat_sessions p ON p.id = a.session_id WHERE s.id = a.sub_session_id AND NOT "
          "s.archived AND p.user_id = $1 AND p.instance_id = $2 AND p.archived")
          .bind(user_id)
          .bind(instance_id)
          .execute(**connection);
  if (!sub_sessions) {
    co_return std::unexpected(std::move(sub_sessions.error()));
  }
  // A date under way ends now; one stamped to start later is cut to its start, the least the
  // table's CHECK allows.
  auto dates =
      co_await query(
          "UPDATE engine.persona_events SET ends_at = GREATEST(now(), started_at + interval '1 "
          "microsecond') WHERE instance_id = $1 AND kind = $2 AND ends_at > now()")
          .bind(instance_id)
          .bind(core::as_str(core::EventKind::OnADate))
          .execute(**connection);
  if (!dates) {
    co_return std::unexpected(std::move(dates.error()));
  }
  // The persona leaves every group with the relationship.
  auto members =
      co_await query("DELETE FROM engine.chat_session_members WHERE member_session_id IN ( SELECT "
                     "id FROM engine.chat_sessions WHERE user_id = $1 AND instance_id = $2)")
          .bind(user_id)
          .bind(instance_id)
          .execute(**connection);
  if (!members) {
    co_return std::unexpected(std::move(members.error()));
  }
  auto memories =
      co_await query(
          "DELETE FROM engine.companion_memories WHERE user_id = $1 AND instance_id = $2")
          .bind(user_id)
          .bind(instance_id)
          .execute(**connection);
  if (!memories) {
    co_return std::unexpected(std::move(memories.error()));
  }
  auto affinity =
      co_await query(
          "DELETE FROM engine.companion_affinity WHERE user_id = $1 AND instance_id = $2")
          .bind(user_id)
          .bind(instance_id)
          .execute(**connection);
  if (!affinity) {
    co_return std::unexpected(std::move(affinity.error()));
  }
  auto character = co_await query("DELETE FROM engine.character_insights WHERE instance_id = $1")
                       .bind(instance_id)
                       .execute(**connection);
  if (!character) {
    co_return std::unexpected(std::move(character.error()));
  }
  auto scene = co_await query("DELETE FROM engine.chat_scene_state WHERE instance_id = $1")
                   .bind(instance_id)
                   .execute(**connection);
  if (!scene) {
    co_return std::unexpected(std::move(scene.error()));
  }
  auto insights = co_await query("DELETE FROM engine.user_insights WHERE instance_id = $1")
                      .bind(instance_id)
                      .execute(**connection);
  if (!insights) {
    co_return std::unexpected(std::move(insights.error()));
  }
  // The scan state goes first: its row is the lock the scanner's claim-guarded writes take, so one
  // in flight finishes before the deletes after it.
  constexpr std::array<std::string_view, 4> SCANNER_TABLES{
      "relationship_scan_state",
      "relationship_episodes",
      "relationship_arcs",
      "relationship_journal",
  };
  for (const std::string_view table : SCANNER_TABLES) {
    auto deleted =
        co_await query(std::format("DELETE FROM engine.{} WHERE instance_id = $1", table))
            .bind(instance_id)
            .execute(**connection);
    if (!deleted) {
      co_return std::unexpected(std::move(deleted.error()));
    }
  }
  // The row also holds the persona's own life, so only the conversation-derived digest is cleared.
  auto digest =
      co_await query("UPDATE engine.persona_story_insights SET digest = '' WHERE instance_id = $1")
          .bind(instance_id)
          .execute(**connection);
  if (!digest) {
    co_return std::unexpected(std::move(digest.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return *archived + *sub_sessions;
}

} // namespace eros::store::repo::session_archive
