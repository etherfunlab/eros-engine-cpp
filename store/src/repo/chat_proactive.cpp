// SPDX-License-Identifier: MIT
#include "eros/store/repo/chat.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::store::repo::chat {

namespace {

namespace asio = boost::asio;

// The body of the two proactive inserts. `conflict_key` names the partial unique index the row is
// unique on; one `ON CONFLICT` takes one arbiter.
asio::awaitable<std::expected<std::optional<ChatMessage>, Error>>
insert_proactive_row(Pool pool, core::Uuid session_id, core::Timestamp since, ProactiveInsert row,
                     std::string conflict_key) {
  std::string sql = std::format(
      "INSERT INTO engine.chat_messages (id, session_id, role, content, generation_id, "
      "assistant_action_type, metadata, llm_attempts, gateway_errors) SELECT $1, $2, "
      "'assistant', $3, $4, 'proactive', $5, $6, $7 WHERE NOT EXISTS ( SELECT 1 FROM "
      "engine.chat_messages WHERE session_id = $2 AND sent_at >= $8 AND "
      "(assistant_action_type IS DISTINCT FROM 'proactive' OR "
      "COALESCE(metadata->>'proactive', '') NOT IN ('holiday', 'birthday')) ) ON CONFLICT "
      "{} WHERE assistant_action_type = 'proactive' DO NOTHING RETURNING *",
      conflict_key);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An error past `begin` returns the connection inside the transaction, and the pool rolls it
  // back, as dropping sqlx's `Transaction` does.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto inserted = co_await query_as<ChatMessage>(std::move(sql))
                      .bind(row.id)
                      .bind(session_id)
                      .bind(row.content)
                      .bind(row.generation_id)
                      .bind(row.metadata)
                      .bind(row.llm_attempts)
                      .bind(row.gateway_errors)
                      .bind(since)
                      .fetch_optional(**connection);
  if (!inserted) {
    co_return std::unexpected(std::move(inserted.error()));
  }
  if (*inserted) {
    auto bumped =
        co_await query("UPDATE engine.chat_sessions SET last_active_at = now() WHERE id = $1")
            .bind(session_id)
            .execute(**connection);
    if (!bumped) {
      co_return std::unexpected(std::move(bumped.error()));
    }
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return std::move(*inserted);
}

} // namespace

asio::awaitable<std::expected<std::optional<ChatMessage>, Error>>
insert_proactive_message(Pool pool, core::Uuid session_id, core::Timestamp since,
                         ProactiveInsert row) {
  return insert_proactive_row(std::move(pool), session_id, since, std::move(row),
                              "(session_id, (metadata->>'local_date'))");
}

asio::awaitable<std::expected<std::optional<ChatMessage>, Error>>
insert_open_message(Pool pool, core::Uuid session_id, core::Timestamp since, ProactiveInsert row) {
  return insert_proactive_row(std::move(pool), session_id, since, std::move(row),
                              "(session_id, (metadata->>'open_key'))");
}

asio::awaitable<std::expected<std::optional<ChatMessage>, Error>>
proactive_greeting_on(Pool pool, core::Uuid session_id, std::string local_date) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ChatMessage>(
      "SELECT * FROM engine.chat_messages WHERE session_id = $1 AND assistant_action_type "
      "= 'proactive' AND metadata->>'local_date' = $2")
      .bind(session_id)
      .bind(local_date)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<std::optional<ChatMessage>, Error>>
open_message(Pool pool, core::Uuid session_id, std::string open_key) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ChatMessage>(
      "SELECT * FROM engine.chat_messages WHERE session_id = $1 AND assistant_action_type "
      "= 'proactive' AND metadata->>'open_key' = $2")
      .bind(session_id)
      .bind(open_key)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<bool, Error>> has_message_since(Pool pool, core::Uuid session_id,
                                                              core::Timestamp since) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<bool>(
      "SELECT EXISTS (SELECT 1 FROM engine.chat_messages WHERE session_id = $1 AND sent_at "
      ">= $2 AND (assistant_action_type IS DISTINCT FROM 'proactive' OR "
      "COALESCE(metadata->>'proactive', '') NOT IN ('holiday', 'birthday')))")
      .bind(session_id)
      .bind(since)
      .fetch_one(**connection);
}

} // namespace eros::store::repo::chat
