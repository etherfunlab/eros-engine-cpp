// SPDX-License-Identifier: MIT
#include "eros/store/repo/decision.hpp"

#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <utility>

namespace eros::store::repo::decision {

namespace asio = boost::asio;

asio::awaitable<std::expected<void, Error>> record(Pool pool, DecisionEventInsert ev) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done = co_await query(
                  "INSERT INTO engine.companion_decision_events (run_id, user_id, session_id, "
                  "message_id, status, action, proposed_action, payload, inputs, generation_id, "
                  "llm_attempts, gateway_errors) VALUES ($1,$2,$3,$4,$5,$6,$7,$8,$9,$10,$11,$12)")
                  .bind(ev.run_id)
                  .bind(ev.user_id)
                  .bind(ev.session_id)
                  .bind(ev.message_id)
                  .bind(ev.status)
                  .bind(ev.action)
                  .bind(ev.proposed_action)
                  .bind(ev.payload)
                  .bind(ev.inputs)
                  .bind(ev.generation_id)
                  .bind(ev.llm_attempts)
                  .bind(ev.gateway_errors)
                  .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

} // namespace eros::store::repo::decision
