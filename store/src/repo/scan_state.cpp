// SPDX-License-Identifier: MIT
#include "eros/store/repo/scan_state.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

namespace eros::store::repo::scan_state {

namespace asio = boost::asio;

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

} // namespace eros::store::repo::scan_state
