// SPDX-License-Identifier: MIT
#include "eros/store/repo/scan_event.hpp"

#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <utility>

namespace eros::store::repo::scan_event {

namespace asio = boost::asio;

asio::awaitable<std::expected<void, Error>> record(Pool pool, ScanEventInsert ev) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done =
      co_await query(
          "INSERT INTO engine.relationship_scan_events (instance_id, kind, status, model, "
          "served_fallback, rows_covered, memories_written, episode_written, journal_written, "
          "generation_id) VALUES ($1, $2, $3, $4, $5, $6, $7, $8, $9, $10)")
          .bind(ev.instance_id)
          .bind(ev.kind)
          .bind(ev.status)
          .bind(ev.model)
          .bind(ev.served_fallback)
          .bind(ev.rows_covered)
          .bind(ev.memories_written)
          .bind(ev.episode_written)
          .bind(ev.journal_written)
          .bind(ev.generation_id)
          .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

} // namespace eros::store::repo::scan_event
