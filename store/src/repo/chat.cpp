// SPDX-License-Identifier: MIT
#include "eros/store/repo/chat.hpp"

#include "eros/core/json.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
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

namespace eros::store::repo::chat {

namespace {

namespace asio = boost::asio;

// The assistant rows answering one user message, oldest first.
constexpr std::string_view REPLAY_CHAIN_SQL =
    "SELECT m.*, g.model AS g_model, g.usage AS g_usage FROM engine.chat_messages m LEFT JOIN "
    "engine.llm_generations g ON g.generation_id = m.generation_id WHERE m.user_message_id = "
    "$1 AND m.role = 'assistant' ORDER BY m.sent_at ASC";

// The sessions a parent session's reads span: itself (`$1`) and the sub-sessions of its dates.
constexpr std::string_view WITH_SUB_SESSIONS =
    "(SELECT $1::uuid UNION ALL SELECT d.sub_session_id FROM engine.activities d WHERE "
    "d.session_id = $1)";

constexpr std::string_view BUMP_LAST_ACTIVE =
    "UPDATE engine.chat_sessions SET last_active_at = now() WHERE id = $1";

// The user row stored under `(session_id, client_msg_id)`.
asio::awaitable<std::expected<std::optional<ChatMessage>, Error>>
user_row_by_client_msg_id(Connection* connection, core::Uuid session_id,
                          std::string client_msg_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await query_as<ChatMessage>(
      "SELECT * FROM engine.chat_messages WHERE session_id = $1 AND client_msg_id = $2 AND role "
      "= 'user' LIMIT 1")
      .bind(session_id)
      .bind(client_msg_id)
      .fetch_optional(*connection);
}

asio::awaitable<std::expected<UpsertUserOutcome, Error>>
upsert_user(Connection* connection, core::Uuid session_id, std::string content,
            std::string client_msg_id, std::string role, std::optional<core::Value> metadata) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto existing = co_await user_row_by_client_msg_id(connection, session_id, client_msg_id);
  if (!existing) {
    co_return std::unexpected(std::move(existing.error()));
  }
  if (*existing) {
    const ChatMessage& row = **existing;
    auto chain = co_await query_as<ReplayMessage>(std::string(REPLAY_CHAIN_SQL))
                     .bind(row.id)
                     .fetch_all(*connection);
    if (!chain) {
      co_return std::unexpected(std::move(chain.error()));
    }
    if (!chain->empty()) {
      co_return UpsertUserOutcome{
          UpsertUserOutcome::Replay{
              .user_message_id = row.id,
              .ghost = false,
              .assistant_chain = std::move(*chain),
          },
      };
    }
    if (row.ghost_decision) {
      co_return UpsertUserOutcome{
          UpsertUserOutcome::Replay{
              .user_message_id = row.id,
              .ghost = true,
              .assistant_chain = {},
          },
      };
    }
    co_return UpsertUserOutcome{UpsertUserOutcome::DuplicateInProgress{row.id}};
  }

  auto id = co_await query_scalar<core::Uuid>(
                "INSERT INTO engine.chat_messages (session_id, role, content, client_msg_id, "
                "metadata) VALUES ($1, $2, $3, $4, $5) RETURNING id")
                .bind(session_id)
                .bind(role)
                .bind(content)
                .bind(client_msg_id)
                .bind(metadata)
                .fetch_one(*connection);
  if (!id) {
    co_return std::unexpected(std::move(id.error()));
  }
  auto bumped = co_await query(std::string(BUMP_LAST_ACTIVE)).bind(session_id).execute(*connection);
  if (!bumped) {
    co_return std::unexpected(std::move(bumped.error()));
  }
  co_return UpsertUserOutcome{UpsertUserOutcome::Inserted{*id}};
}

// One assistant row, inside the caller's transaction.
asio::awaitable<std::expected<void, Error>> insert_assistant_row(Connection* connection,
                                                                 core::Uuid session_id,
                                                                 core::Uuid user_message_id,
                                                                 AssistantInsert row) {
  std::optional<std::string> pre_filter;
  std::optional<std::string> filter_model;
  std::optional<core::Value> filter_triggers;
  std::optional<std::string> f_client_msg_id;
  std::optional<std::string> f_generation_id;
  if (row.filter_audit) {
    FilterAudit& audit = *row.filter_audit;
    pre_filter = std::move(audit.pre_filter_content);
    filter_model = std::move(audit.filter_model);
    // JSON null is written as SQL NULL, so `filter_triggers IS NULL` means no predicate fired.
    if (!audit.filter_triggers.is_null()) {
      filter_triggers = std::move(audit.filter_triggers);
    }
    f_client_msg_id = std::move(audit.f_client_msg_id);
    f_generation_id = std::move(audit.f_generation_id);
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto inserted =
      co_await query(
          "INSERT INTO engine.chat_messages (id, session_id, role, content, user_message_id, "
          "continues_from_message_id, truncated, generation_id, assistant_action_type, "
          "pre_filter_content, filter_model, filter_triggers, f_client_msg_id, f_generation_id, "
          "metadata, llm_attempts, gateway_errors, speaker_session_id) VALUES ($1, $2, "
          "'assistant', $3, $4, $5, $6, $7, $8, $9, $10, $11, $12, $13, $14, $15, $16, $17)")
          .bind(row.id)
          .bind(session_id)
          .bind(row.content)
          .bind(user_message_id)
          .bind(row.continues_from_message_id)
          .bind(row.truncated)
          .bind(row.generation_id)
          .bind(row.assistant_action_type)
          .bind(pre_filter)
          .bind(filter_model)
          .bind(filter_triggers)
          .bind(f_client_msg_id)
          .bind(f_generation_id)
          .bind(row.metadata)
          .bind(row.llm_attempts)
          .bind(row.gateway_errors)
          .bind(row.speaker_session_id)
          .execute(*connection);
  if (!inserted) {
    co_return std::unexpected(std::move(inserted.error()));
  }
  co_return std::expected<void, Error>{};
}

// The user row of an image-edit instruction: its id.
asio::awaitable<std::expected<core::Uuid, Error>> insert_instruction(Connection* connection,
                                                                     core::Uuid session_id,
                                                                     std::string instruction,
                                                                     core::Uuid source_message_id) {
  const core::Value metadata{{"reply_to_message_id", source_message_id.to_string()}};
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await query_scalar<core::Uuid>(
      "INSERT INTO engine.chat_messages (session_id, role, content, metadata) VALUES ($1, "
      "'user', $2, $3) RETURNING id")
      .bind(session_id)
      .bind(instruction)
      .bind(metadata)
      .fetch_one(*connection);
}

} // namespace

std::expected<ChatSession, Error> from_row(const Row& row,
                                           std::type_identity<ChatSession> /*type*/) {
  RowReader r{row};
  return r.finish(ChatSession{
      .id = r.get<core::Uuid>("id"),
      .user_id = r.get<core::Uuid>("user_id"),
      .instance_id = r.get<std::optional<core::Uuid>>("instance_id"),
      .is_converted = r.get<bool>("is_converted"),
      .last_active_at = r.get<core::Timestamp>("last_active_at"),
      .metadata = r.get<core::Value>("metadata"),
      .channel = r.get<std::string>("channel"),
      .title = r.get_or_default<std::optional<std::string>>("title"),
      .classified_at = r.get<std::optional<core::Timestamp>>("classified_at"),
      .classification_claimed_at =
          r.get<std::optional<core::Timestamp>>("classification_claimed_at"),
      .created_at = r.get<core::Timestamp>("created_at"),
  });
}

std::expected<ChatMessage, Error> from_row(const Row& row,
                                           std::type_identity<ChatMessage> /*type*/) {
  RowReader r{row};
  return r.finish(ChatMessage{
      .id = r.get<core::Uuid>("id"),
      .session_id = r.get<core::Uuid>("session_id"),
      .role = r.get<std::string>("role"),
      .content = r.get<std::string>("content"),
      .sent_at = r.get<core::Timestamp>("sent_at"),
      .client_msg_id = r.get<std::optional<std::string>>("client_msg_id"),
      .ghost_decision = r.get<bool>("ghost_decision"),
      .user_message_id = r.get<std::optional<core::Uuid>>("user_message_id"),
      .continues_from_message_id = r.get<std::optional<core::Uuid>>("continues_from_message_id"),
      .truncated = r.get<bool>("truncated"),
      .generation_id = r.get<std::optional<std::string>>("generation_id"),
      .assistant_action_type = r.get<std::optional<std::string>>("assistant_action_type"),
      .channel = r.get<std::optional<std::string>>("channel"),
      .pre_filter_content = r.get<std::optional<std::string>>("pre_filter_content"),
      .metadata = r.get<std::optional<core::Value>>("metadata"),
      .read_at = r.get<std::optional<core::Timestamp>>("read_at"),
      .speaker_session_id = r.get_or_default<std::optional<core::Uuid>>("speaker_session_id"),
      .reaction = r.get_or_default<std::optional<std::string>>("reaction"),
      .reacted_at = r.get_or_default<std::optional<core::Timestamp>>("reacted_at"),
  });
}

std::expected<ReplayMessage, Error> from_row(const Row& row,
                                             std::type_identity<ReplayMessage> /*type*/) {
  RowReader r{row};
  return r.finish(ReplayMessage{
      .msg = r.flatten<ChatMessage>(),
      .model = r.get<std::optional<std::string>>("g_model"),
      .usage = r.get<std::optional<core::Value>>("g_usage"),
  });
}

std::expected<ReactedMessage, Error> from_row(const Row& row,
                                              std::type_identity<ReactedMessage> /*type*/) {
  RowReader r{row};
  return r.finish(ReactedMessage{
      .role = r.get<std::string>("role"),
      .content = r.get<std::string>("content"),
      .is_image = r.get<bool>("is_image"),
      .is_action = r.get<bool>("is_action"),
      .has_image_url = r.get<bool>("has_image_url"),
      .reaction = r.get<std::string>("reaction"),
  });
}

asio::awaitable<std::expected<ChatSession, Error>>
create_session_with_metadata(Pool pool, core::Uuid user_id, core::Uuid instance_id,
                             core::Value metadata, std::string channel) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ChatSession>(
      "INSERT INTO engine.chat_sessions (user_id, instance_id, metadata, channel) VALUES ($1, "
      "$2, $3, $4) RETURNING *")
      .bind(user_id)
      .bind(instance_id)
      .bind(metadata)
      .bind(channel)
      .fetch_one(**connection);
}

asio::awaitable<std::expected<std::optional<ChatSession>, Error>>
get_session(Pool pool, core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ChatSession>(
      "SELECT * FROM engine.chat_sessions WHERE id = $1 AND NOT archived")
      .bind(session_id)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<std::optional<ChatSession>, Error>>
resume_latest_session(Pool pool, core::Uuid user_id, core::Uuid instance_id, std::string channel) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ChatSession>(
      "UPDATE engine.chat_sessions SET last_active_at = now() WHERE id = ( SELECT id FROM "
      "engine.chat_sessions WHERE user_id = $1 AND instance_id = $2 AND channel = $3 AND NOT "
      "archived ORDER BY last_active_at DESC LIMIT 1 ) RETURNING *")
      .bind(user_id)
      .bind(instance_id)
      .bind(channel)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<std::vector<ChatMessage>, Error>>
history(Pool pool, core::Uuid session_id, std::int64_t limit, std::int64_t offset) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows = co_await query_as<ChatMessage>(
                  "SELECT * FROM engine.chat_messages WHERE session_id = $1 ORDER BY sent_at "
                  "DESC LIMIT $2 OFFSET $3")
                  .bind(session_id)
                  .bind(limit)
                  .bind(offset)
                  .fetch_all(**connection);
  if (rows) {
    std::ranges::reverse(*rows);
  }
  co_return rows;
}

asio::awaitable<std::expected<std::vector<ChatMessage>, Error>>
history_up_to(Pool pool, core::Uuid session_id, core::Uuid anchor_id, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows = co_await query_as<ChatMessage>(
                  "SELECT m.* FROM engine.chat_messages m, (SELECT sent_at, id FROM "
                  "engine.chat_messages WHERE id = $2 AND session_id = $1) a WHERE m.session_id "
                  "= $1 AND (m.sent_at, m.id) <= (a.sent_at, a.id) ORDER BY m.sent_at DESC, m.id "
                  "DESC LIMIT $3")
                  .bind(session_id)
                  .bind(anchor_id)
                  .bind(limit)
                  .fetch_all(**connection);
  if (rows) {
    std::ranges::reverse(*rows);
  }
  co_return rows;
}

asio::awaitable<std::expected<std::optional<ChatMessage>, Error>>
message_by_id_in_session(Pool pool, core::Uuid session_id, core::Uuid id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ChatMessage>(
      "SELECT * FROM engine.chat_messages WHERE id = $1 AND session_id = $2")
      .bind(id)
      .bind(session_id)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<std::vector<ReactedMessage>, Error>>
reactions_since_previous_user_row(Pool pool, core::Uuid session_id, core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ReactedMessage>(
      "WITH cur AS ( SELECT sent_at FROM engine.chat_messages WHERE id = $2 AND session_id = $1 "
      ") SELECT m.role, CASE WHEN m.role = 'user' THEN "
      "COALESCE(NULLIF(btrim(m.pre_filter_content), ''), m.content) ELSE m.content END AS "
      "content, COALESCE(m.metadata ? 'image', false) AS is_image, COALESCE(m.metadata ? "
      "'action', false) AS is_action, COALESCE(m.metadata ? 'image_url', false) AS "
      "has_image_url, m.reaction FROM engine.chat_messages m, cur WHERE m.session_id = $1 AND "
      "m.reaction IS NOT NULL AND m.channel IS DISTINCT FROM 'product_qa' AND m.reacted_at <= "
      "cur.sent_at AND m.reacted_at > COALESCE( (SELECT p.sent_at FROM engine.chat_messages p "
      "WHERE p.session_id = $1 AND p.role = 'user' AND p.sent_at < cur.sent_at ORDER BY "
      "p.sent_at DESC LIMIT 1), '-infinity'::timestamptz) ORDER BY m.reacted_at")
      .bind(session_id)
      .bind(user_message_id)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::vector<std::optional<core::Value>>, Error>>
user_action_metadata(Pool pool, core::Uuid session_id, std::optional<core::Uuid> before,
                     std::int64_t limit) {
  std::string sql = std::format(
      "SELECT x.metadata FROM {} s(id) CROSS JOIN LATERAL ( SELECT m.metadata, m.sent_at, m.id "
      "FROM engine.chat_messages m WHERE m.session_id = s.id AND m.role = 'user' AND m.channel "
      "IS NULL AND ($2::uuid IS NULL OR (m.sent_at, m.id) < (SELECT a.sent_at, a.id FROM "
      "engine.chat_messages a WHERE a.id = $2 AND a.session_id IN {})) ORDER BY m.sent_at DESC, "
      "m.id DESC LIMIT $3) x ORDER BY x.sent_at DESC, x.id DESC LIMIT $3",
      WITH_SUB_SESSIONS, WITH_SUB_SESSIONS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<std::optional<core::Value>>(std::move(sql))
      .bind(session_id)
      .bind(before)
      .bind(limit)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<UpsertUserOutcome, Error>>
upsert_user_message_in_tx(Connection& connection, core::Uuid session_id, std::string content,
                          std::string client_msg_id, std::string role,
                          std::optional<core::Value> metadata) {
  return upsert_user(&connection, session_id, std::move(content), std::move(client_msg_id),
                     std::move(role), std::move(metadata));
}

asio::awaitable<std::expected<bool, Error>> has_user_message(Pool pool, core::Uuid session_id,
                                                             std::string client_msg_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row =
      co_await user_row_by_client_msg_id(&**connection, session_id, std::move(client_msg_id));
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  co_return row->has_value();
}

asio::awaitable<std::expected<void, Error>>
insert_assistant_batch(Pool pool, core::Uuid session_id, core::Uuid user_message_id,
                       std::vector<AssistantInsert> rows) {
  if (rows.empty()) {
    co_return std::expected<void, Error>{};
  }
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
    co_return begun;
  }
  for (AssistantInsert& row : rows) {
    auto inserted =
        co_await insert_assistant_row(&**connection, session_id, user_message_id, std::move(row));
    if (!inserted) {
      co_return inserted;
    }
  }
  auto bumped =
      co_await query(std::string(BUMP_LAST_ACTIVE)).bind(session_id).execute(**connection);
  if (!bumped) {
    co_return std::unexpected(std::move(bumped.error()));
  }
  co_return co_await commit(**connection);
}

asio::awaitable<std::expected<void, Error>> mark_user_message_ghosted(Pool pool,
                                                                      core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done = co_await query("UPDATE engine.chat_messages SET ghost_decision = true WHERE id = $1 "
                             "AND role = 'user' AND ghost_decision = false")
                  .bind(user_message_id)
                  .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<std::optional<ChatMessage>, Error>>
latest_user_message(Pool pool, core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ChatMessage>(
      "SELECT * FROM engine.chat_messages WHERE session_id = $1 AND role = 'user' ORDER BY "
      "sent_at DESC, id DESC LIMIT 1")
      .bind(session_id)
      .fetch_optional(**connection);
}

asio::awaitable<
    std::expected<std::optional<std::pair<core::MemoryScope, core::AffinityScope>>, Error>>
latest_scopes(Pool pool, core::Uuid session_id) {
  using Scopes = std::optional<std::pair<core::MemoryScope, core::AffinityScope>>;
  std::string sql = std::format(
      "SELECT x.memory_scope, x.affinity_scope FROM {} s(id) CROSS JOIN LATERAL ( SELECT "
      "m.metadata->'memory_scope' AS memory_scope, m.metadata->'affinity_scope' AS "
      "affinity_scope, m.sent_at, m.id FROM engine.chat_messages m WHERE m.session_id = s.id AND "
      "m.role = 'assistant' AND m.metadata ? 'memory_scope' AND m.metadata ? 'affinity_scope' AND "
      "m.metadata->>'proactive' IS DISTINCT FROM 'life_choice' ORDER BY m.sent_at DESC, m.id DESC "
      "LIMIT 1) x ORDER BY x.sent_at DESC, x.id DESC LIMIT 1",
      WITH_SUB_SESSIONS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row = co_await query_as<std::tuple<core::Value, core::Value>>(std::move(sql))
                 .bind(session_id)
                 .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return Scopes{};
  }
  // `serde_json::from_value(..).ok()?` for each.
  try {
    auto memory = core::Json(std::get<0>(**row)).get<core::MemoryScope>();
    auto affinity = core::Json(std::get<1>(**row)).get<core::AffinityScope>();
    co_return Scopes{std::pair{memory, affinity}};
  } catch (const core::Json::exception&) {
    co_return Scopes{};
  }
}

asio::awaitable<std::expected<std::vector<ReplayMessage>, Error>>
replay_chain(Pool pool, core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ReplayMessage>(std::string(REPLAY_CHAIN_SQL))
      .bind(user_message_id)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<core::Uuid, Error>>
insert_instruction_row(Pool pool, core::Uuid session_id, std::string instruction,
                       core::Uuid source_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await insert_instruction(&**connection, session_id, std::move(instruction),
                                        source_message_id);
}

asio::awaitable<std::expected<void, Error>> nudge_sent_at_after(Pool pool, core::Uuid row_id,
                                                                core::Uuid after_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done =
      co_await query(
          "UPDATE engine.chat_messages SET sent_at = GREATEST(sent_at, (SELECT sent_at + "
          "interval '1 microsecond' FROM engine.chat_messages WHERE id = $2)) WHERE id = $1")
          .bind(row_id)
          .bind(after_id)
          .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<core::Uuid, Error>>
insert_instruction_turn(Pool pool, core::Uuid session_id, std::string instruction,
                        core::Uuid source_message_id, AssistantInsert row) {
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
  auto user_message_id = co_await insert_instruction(&**connection, session_id,
                                                     std::move(instruction), source_message_id);
  if (!user_message_id) {
    co_return std::unexpected(std::move(user_message_id.error()));
  }
  const core::Uuid row_id = row.id;
  auto inserted =
      co_await insert_assistant_row(&**connection, session_id, *user_message_id, std::move(row));
  if (!inserted) {
    co_return std::unexpected(std::move(inserted.error()));
  }
  // One transaction has one `now()`, so both rows' `sent_at` would tie, and history orders by it
  // alone.
  auto stamped =
      co_await query(
          "UPDATE engine.chat_messages SET sent_at = GREATEST(clock_timestamp(), now() + "
          "interval '1 microsecond') WHERE id = $1")
          .bind(row_id)
          .execute(**connection);
  if (!stamped) {
    co_return std::unexpected(std::move(stamped.error()));
  }
  auto bumped =
      co_await query(std::string(BUMP_LAST_ACTIVE)).bind(session_id).execute(**connection);
  if (!bumped) {
    co_return std::unexpected(std::move(bumped.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return *user_message_id;
}

} // namespace eros::store::repo::chat
