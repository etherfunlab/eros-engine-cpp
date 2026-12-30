// SPDX-License-Identifier: MIT
#include "eros/store/repo/session_archive.hpp"

#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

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

} // namespace eros::store::repo::session_archive
