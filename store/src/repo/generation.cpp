// SPDX-License-Identifier: MIT
#include "eros/store/repo/generation.hpp"

#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <utility>

namespace eros::store::repo::generation {

namespace asio = boost::asio;

asio::awaitable<std::expected<void, Error>> record(Pool pool, LlmGenerationInsert g) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done = co_await query("INSERT INTO engine.llm_generations (generation_id, session_id, "
                             "task, model, served_model, usage) VALUES ($1,$2,$3,$4,$5,$6) ON "
                             "CONFLICT (generation_id) DO NOTHING")
                  .bind(g.generation_id)
                  .bind(g.session_id)
                  .bind(g.task)
                  .bind(g.model)
                  .bind(g.served_model)
                  .bind(g.usage)
                  .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

} // namespace eros::store::repo::generation
