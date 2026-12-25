// SPDX-License-Identifier: MIT
#include "eros/store/repo/profile_state.hpp"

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

namespace eros::store::repo::profile_state {

namespace {

namespace asio = boost::asio;

constexpr std::string_view COLUMNS = "user_id, pending_facts, last_fact_at, last_rebuilt_at, "
                                     "rebuild_failures, claimed_at, rebuild_due";

} // namespace

std::expected<ProfileState, Error> from_row(const Row& row,
                                            std::type_identity<ProfileState> /*type*/) {
  RowReader r{row};
  return r.finish(ProfileState{
      .user_id = r.get<core::Uuid>("user_id"),
      .pending_facts = r.get<std::int32_t>("pending_facts"),
      .last_fact_at = r.get<std::optional<core::Timestamp>>("last_fact_at"),
      .last_rebuilt_at = r.get<std::optional<core::Timestamp>>("last_rebuilt_at"),
      .rebuild_failures = r.get<std::int32_t>("rebuild_failures"),
      .claimed_at = r.get<std::optional<core::Timestamp>>("claimed_at"),
      .rebuild_due = r.get<bool>("rebuild_due"),
  });
}

asio::awaitable<std::expected<std::optional<std::int32_t>, Error>>
bump(Pool pool, core::Uuid user_id, std::int32_t n) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<std::int32_t>(
      "INSERT INTO engine.human_profile_state (user_id, pending_facts, last_fact_at) SELECT $1, "
      "$2, now() WHERE NOT EXISTS (SELECT 1 FROM engine.user_erasures WHERE user_id = $1) ON "
      "CONFLICT (user_id) DO UPDATE SET pending_facts = human_profile_state.pending_facts + "
      "EXCLUDED.pending_facts, last_fact_at = now() RETURNING pending_facts")
      .bind(user_id)
      .bind(n)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<std::optional<ClaimToken>, Error>>
claim(Pool pool, core::Uuid user_id, std::chrono::seconds stale) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<ClaimToken>(
      "UPDATE engine.human_profile_state SET claimed_at = clock_timestamp() WHERE user_id = $1 AND "
      "pending_facts > 0 AND (claimed_at IS NULL OR claimed_at < now() - make_interval(secs => "
      "$2::float8)) RETURNING claimed_at")
      .bind(user_id)
      .bind(std::int64_t{stale.count()})
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<std::vector<std::tuple<core::Uuid, ClaimToken>>, Error>>
claim_due(Pool pool, std::chrono::seconds idle, std::chrono::seconds stale, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<std::tuple<core::Uuid, ClaimToken>>(
      "UPDATE engine.human_profile_state SET claimed_at = clock_timestamp() WHERE user_id IN ( "
      "SELECT user_id FROM engine.human_profile_state WHERE pending_facts > 0 AND ((rebuild_due "
      "AND rebuild_failures = 0) OR last_fact_at < now() - make_interval(secs => $1::float8)) AND "
      "(claimed_at IS NULL OR claimed_at < now() - make_interval(secs => $2::float8)) ORDER BY "
      "rebuild_due DESC, last_fact_at LIMIT $3 FOR UPDATE SKIP LOCKED) RETURNING user_id, "
      "claimed_at")
      .bind(std::int64_t{idle.count()})
      .bind(std::int64_t{stale.count()})
      .bind(limit)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::optional<ClaimToken>, Error>>
refresh_claim(Pool pool, core::Uuid user_id, ClaimToken token) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<ClaimToken>(
      "UPDATE engine.human_profile_state SET claimed_at = clock_timestamp() WHERE user_id = $1 AND "
      "claimed_at = $2 RETURNING claimed_at")
      .bind(user_id)
      .bind(token)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<void, Error>> finish_ok(Pool pool, core::Uuid user_id,
                                                      ClaimToken token) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto finished = co_await query("UPDATE engine.human_profile_state SET pending_facts = 0, "
                                 "last_rebuilt_at = now(), rebuild_failures = 0, rebuild_due = "
                                 "false, claimed_at = NULL WHERE user_id = $1 AND claimed_at = $2")
                      .bind(user_id)
                      .bind(token)
                      .execute(**connection);
  if (!finished) {
    co_return std::unexpected(std::move(finished.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<void, Error>> finish_failed(Pool pool, core::Uuid user_id,
                                                          ClaimToken token) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto finished =
      co_await query(
          "UPDATE engine.human_profile_state SET pending_facts = CASE WHEN rebuild_failures + 1 >= "
          "$2 THEN 0 ELSE pending_facts END, rebuild_due = rebuild_due AND rebuild_failures + 1 < "
          "$2, rebuild_failures = CASE WHEN rebuild_failures + 1 >= $2 THEN 0 ELSE "
          "rebuild_failures + 1 END, last_fact_at = now(), claimed_at = NULL WHERE user_id = $1 "
          "AND claimed_at = $3")
          .bind(user_id)
          .bind(MAX_REBUILD_FAILURES)
          .bind(token)
          .execute(**connection);
  if (!finished) {
    co_return std::unexpected(std::move(finished.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<std::optional<ProfileState>, Error>> load(Pool pool,
                                                                        core::Uuid user_id) {
  std::string sql =
      std::format("SELECT {} FROM engine.human_profile_state WHERE user_id = $1", COLUMNS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ProfileState>(std::move(sql))
      .bind(user_id)
      .fetch_optional(**connection);
}

} // namespace eros::store::repo::profile_state
