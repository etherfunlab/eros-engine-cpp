// SPDX-License-Identifier: MIT
#include "eros/store/repo/insight.hpp"

#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <utility>

namespace eros::store::repo::insight {

namespace asio = boost::asio;

asio::awaitable<std::expected<void, Error>> record(Pool pool, InsightEventInsert ev) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto inserted =
      co_await query(
          "INSERT INTO engine.human_insights_events (run_id, user_id, session_id, message_id, "
          "stage, status, payload, generation_id) VALUES ($1,$2,$3,$4,$5,$6,$7,$8)")
          .bind(ev.run_id)
          .bind(ev.user_id)
          .bind(ev.session_id)
          .bind(ev.message_id)
          .bind(ev.stage)
          .bind(ev.status)
          .bind(ev.payload)
          .bind(ev.generation_id)
          .execute(**connection);
  if (!inserted) {
    co_return std::unexpected(std::move(inserted.error()));
  }
  co_return std::expected<void, Error>{};
}

} // namespace eros::store::repo::insight
