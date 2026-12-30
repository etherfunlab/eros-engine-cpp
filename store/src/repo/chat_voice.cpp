// SPDX-License-Identifier: MIT
#include "eros/store/repo/chat.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace eros::store::repo::chat {

namespace asio = boost::asio;

asio::awaitable<std::expected<VoiceUserInsert, Error>>
insert_voice_user_message(Pool pool, core::Uuid session_id, std::string content,
                          std::string client_msg_id, std::optional<core::Value> metadata) {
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
  auto inserted =
      co_await query_scalar<core::Uuid>(
          "INSERT INTO engine.chat_messages (session_id, role, content, client_msg_id, "
          "channel, metadata) VALUES ($1, 'user', $2, $3, 'voice', $4) ON CONFLICT "
          "(session_id, client_msg_id) WHERE client_msg_id IS NOT NULL DO NOTHING RETURNING id")
          .bind(session_id)
          .bind(content)
          .bind(client_msg_id)
          .bind(metadata)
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
    auto committed = co_await commit(**connection);
    if (!committed) {
      co_return std::unexpected(std::move(committed.error()));
    }
    co_return VoiceUserInsert{VoiceUserInsert::Inserted{**inserted}};
  }
  // The unique index covers every channel, so the row in the way may be a text one.
  auto existing =
      co_await query_scalar<core::Uuid>(
          "SELECT id FROM engine.chat_messages WHERE session_id = $1 AND client_msg_id = $2 "
          "LIMIT 1")
          .bind(session_id)
          .bind(client_msg_id)
          .fetch_one(**connection);
  if (!existing) {
    co_return std::unexpected(std::move(existing.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return VoiceUserInsert{VoiceUserInsert::Duplicate{*existing}};
}

asio::awaitable<std::expected<void, Error>> insert_voice_assistant_message(
    Pool pool, core::Uuid session_id, core::Uuid user_message_id, core::Uuid id,
    std::string content, std::optional<std::string> generation_id, bool truncated,
    std::optional<core::Value> metadata, std::optional<core::Value> llm_attempts,
    std::optional<core::Value> gateway_errors) {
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
  // The row `upsert_voice_interrupt` locks first too, so the marker the insert reads cannot
  // change under it.
  auto locked = co_await query("SELECT 1 FROM engine.chat_messages WHERE id = $1 FOR UPDATE")
                    .bind(user_message_id)
                    .execute(**connection);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  auto inserted =
      co_await query(
          "INSERT INTO engine.chat_messages AS m (id, session_id, role, content, "
          "user_message_id, truncated, generation_id, assistant_action_type, channel, "
          "metadata, llm_attempts, gateway_errors) SELECT $1, $2, 'assistant', $3, $4, $5, $6, "
          "'reply', 'voice', $7, $8, $9 WHERE NOT ( COALESCE((SELECT "
          "u.metadata->>'voice_interrupt' FROM engine.chat_messages u WHERE u.id = $4), "
          "'false')::bool AND NOT EXISTS ( SELECT 1 FROM engine.chat_messages a WHERE "
          "a.user_message_id = $4 AND a.role = 'assistant' AND a.channel = 'voice' ) ) ON "
          "CONFLICT (user_message_id) WHERE role = 'assistant' AND channel = 'voice' DO UPDATE "
          "SET content = CASE WHEN m.metadata ? 'voice_interrupt' THEN m.content ELSE "
          "EXCLUDED.content END, truncated = CASE WHEN m.metadata ? 'voice_interrupt' THEN "
          "m.truncated ELSE EXCLUDED.truncated END, generation_id = EXCLUDED.generation_id, "
          "llm_attempts = EXCLUDED.llm_attempts, gateway_errors = EXCLUDED.gateway_errors")
          .bind(id)
          .bind(session_id)
          .bind(content)
          .bind(user_message_id)
          .bind(truncated)
          .bind(generation_id)
          .bind(metadata)
          .bind(llm_attempts)
          .bind(gateway_errors)
          .execute(**connection);
  if (!inserted) {
    co_return std::unexpected(std::move(inserted.error()));
  }
  auto bumped =
      co_await query("UPDATE engine.chat_sessions SET last_active_at = now() WHERE id = $1")
          .bind(session_id)
          .execute(**connection);
  if (!bumped) {
    co_return std::unexpected(std::move(bumped.error()));
  }
  co_return co_await commit(**connection);
}

asio::awaitable<std::expected<std::optional<ChatSession>, Error>>
latest_sibling_voice_session(Pool pool, core::Uuid user_id, core::Uuid instance_id,
                             core::Uuid exclude_session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ChatSession>(
      "SELECT * FROM engine.chat_sessions WHERE user_id = $1 AND instance_id = $2 AND "
      "channel = 'voice' AND id <> $3 AND NOT archived ORDER BY last_active_at DESC LIMIT 1")
      .bind(user_id)
      .bind(instance_id)
      .bind(exclude_session_id)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<std::uint64_t, Error>>
set_voice_bootstrap(Pool pool, core::Uuid session_id, core::Value snapshot) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query(
      "UPDATE engine.chat_sessions SET metadata = metadata || "
      "jsonb_build_object('voice_bootstrap', $2::jsonb) WHERE id = $1 AND NOT (metadata ? "
      "'voice_bootstrap')")
      .bind(session_id)
      .bind(snapshot)
      .execute(**connection);
}

asio::awaitable<std::expected<std::optional<VoiceTurnRepair>, Error>>
voice_turn_repair_state(Pool pool, core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row =
      co_await query_as<std::tuple<std::string, bool, bool>>(
          "SELECT u.content, COALESCE(u.metadata->>'voice_interrupt', 'false')::bool, EXISTS ( "
          "SELECT 1 FROM engine.chat_messages a WHERE a.user_message_id = u.id AND a.role = "
          "'assistant' AND a.channel = 'voice' ) FROM engine.chat_messages u WHERE u.id = $1 "
          "AND u.role = 'user' AND u.channel = 'voice'")
          .bind(user_message_id)
          .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return std::optional<VoiceTurnRepair>{};
  }
  auto& [content, interrupted, has_reply] = **row;
  co_return std::optional<VoiceTurnRepair>{VoiceTurnRepair{
      .has_reply = has_reply,
      .interrupted = interrupted,
      .content = std::move(content),
  }};
}

asio::awaitable<std::expected<LatestTurnLookup, Error>>
resolve_latest_voice_user_turn(Pool pool, core::Uuid session_id, std::string client_msg_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row =
      co_await query_as<std::tuple<core::Uuid, bool>>(
          "SELECT m.id, m.id = ( SELECT l.id FROM engine.chat_messages l WHERE l.session_id = "
          "$1 AND l.role = 'user' AND l.channel = 'voice' ORDER BY l.sent_at DESC, l.id DESC "
          "LIMIT 1 ) FROM engine.chat_messages m WHERE m.session_id = $1 AND m.client_msg_id = "
          "$2 AND m.role = 'user' AND m.channel = 'voice'")
          .bind(session_id)
          .bind(client_msg_id)
          .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return LatestTurnLookup{LatestTurnLookup::NotFound{}};
  }
  const auto [id, latest] = **row;
  if (!latest) {
    co_return LatestTurnLookup{LatestTurnLookup::Stale{}};
  }
  co_return LatestTurnLookup{LatestTurnLookup::Latest{id}};
}

asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
upsert_voice_interrupt(Pool pool, core::Uuid session_id, core::Uuid user_message_id,
                       core::Uuid candidate_assistant_id, std::string spoken_text) {
  constexpr std::string_view MARKER = R"({"voice_interrupt": true})";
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
  // First, for its lock on the user row, which `insert_voice_assistant_message` takes before it
  // reads the marker: with nothing played there is no assistant row to conflict on.
  auto marked = co_await query(
                    "UPDATE engine.chat_messages SET metadata = COALESCE(metadata, '{}'::jsonb) || "
                    "$2::jsonb WHERE id = $1")
                    .bind(user_message_id)
                    .bind(MARKER)
                    .execute(**connection);
  if (!marked) {
    co_return std::unexpected(std::move(marked.error()));
  }
  std::optional<core::Uuid> assistant_id;
  if (spoken_text.empty()) {
    auto reply =
        co_await query_scalar<core::Uuid>(
            "UPDATE engine.chat_messages SET metadata = COALESCE(metadata, '{}'::jsonb) || "
            "$2::jsonb WHERE user_message_id = $1 AND role = 'assistant' AND channel = 'voice' "
            "RETURNING id")
            .bind(user_message_id)
            .bind(MARKER)
            .fetch_optional(**connection);
    if (!reply) {
      co_return std::unexpected(std::move(reply.error()));
    }
    assistant_id = *reply;
  } else {
    auto reply =
        co_await query_scalar<core::Uuid>(
            "INSERT INTO engine.chat_messages AS m (id, session_id, role, content, "
            "user_message_id, truncated, assistant_action_type, channel, metadata) VALUES ($1, "
            "$2, 'assistant', $3, $4, true, 'reply', 'voice', $5::jsonb) ON CONFLICT "
            "(user_message_id) WHERE role = 'assistant' AND channel = 'voice' DO UPDATE SET "
            "content = EXCLUDED.content, truncated = true, metadata = COALESCE(m.metadata, "
            "'{}'::jsonb) || EXCLUDED.metadata RETURNING m.id")
            .bind(candidate_assistant_id)
            .bind(session_id)
            .bind(spoken_text)
            .bind(user_message_id)
            .bind(MARKER)
            .fetch_one(**connection);
    if (!reply) {
      co_return std::unexpected(std::move(reply.error()));
    }
    assistant_id = *reply;
  }
  auto bumped =
      co_await query("UPDATE engine.chat_sessions SET last_active_at = now() WHERE id = $1")
          .bind(session_id)
          .execute(**connection);
  if (!bumped) {
    co_return std::unexpected(std::move(bumped.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return assistant_id;
}

} // namespace eros::store::repo::chat
