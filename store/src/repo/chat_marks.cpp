// SPDX-License-Identifier: MIT
#include "eros/store/repo/chat.hpp"

#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/session_archive.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace eros::store::repo::chat {

namespace {

namespace asio = boost::asio;

// One statement on a connection of its own: how many rows it changed.
asio::awaitable<std::expected<std::uint64_t, Error>> execute_on(Pool pool, Query statement) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await std::move(statement).execute(**connection);
}

// `execute_on`, the count dropped.
asio::awaitable<std::expected<void, Error>> run_on(Pool pool, Query statement) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto done = co_await execute_on(std::move(pool), std::move(statement));
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

} // namespace

asio::awaitable<std::expected<std::optional<std::pair<std::string, core::Timestamp>>, Error>>
set_reaction(Pool pool, core::Uuid message_id, std::string emoji) {
  using Reaction = std::optional<std::pair<std::string, core::Timestamp>>;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row =
      co_await query_as<std::tuple<std::string, core::Timestamp>>(
          "UPDATE engine.chat_messages SET reaction = $2, reacted_at = CASE WHEN reaction IS "
          "NOT DISTINCT FROM $2 THEN reacted_at ELSE now() END WHERE id = $1 AND role = "
          "'assistant' RETURNING reaction, reacted_at")
          .bind(message_id)
          .bind(emoji)
          .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return Reaction{};
  }
  auto& [reaction, reacted_at] = **row;
  co_return Reaction{std::pair{std::move(reaction), reacted_at}};
}

asio::awaitable<std::expected<bool, Error>> set_character_reaction_if_live(Pool pool,
                                                                           core::Uuid session_id,
                                                                           core::Uuid message_id,
                                                                           std::string emoji) {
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
  auto live = co_await session_archive::lock_live_session(**connection, session_id);
  if (!live) {
    co_return std::unexpected(std::move(live.error()));
  }
  if (!*live) {
    // Upstream drops the transaction, whose rollback cannot fail its answer.
    std::ignore = co_await rollback(**connection);
    co_return false;
  }
  auto written =
      co_await query(
          "UPDATE engine.chat_messages SET reaction = $3, reacted_at = clock_timestamp() WHERE "
          "id = $2 AND session_id = $1 AND role = 'user' AND reaction IS NULL")
          .bind(session_id)
          .bind(message_id)
          .bind(emoji)
          .execute(**connection);
  if (!written) {
    co_return std::unexpected(std::move(written.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return *written > 0;
}

asio::awaitable<std::expected<void, Error>> clear_reaction(Pool pool, core::Uuid message_id) {
  return run_on(
      std::move(pool),
      query("UPDATE engine.chat_messages SET reaction = NULL, reacted_at = NULL WHERE id = $1 "
            "AND role = 'assistant'")
          .bind(message_id));
}

asio::awaitable<std::expected<void, Error>> set_needs(Pool pool, core::Uuid user_message_id,
                                                      core::Needs needs) {
  return run_on(std::move(pool),
                query("UPDATE engine.chat_messages SET metadata = jsonb_set(COALESCE(metadata, "
                      "'{}'::jsonb), '{needs}', $2) WHERE id = $1 AND role = 'user'")
                    .bind(user_message_id)
                    .bind(core::Value(core::Json(needs))));
}

asio::awaitable<std::expected<void, Error>>
mark_user_message_product_qa(Pool pool, core::Uuid user_message_id) {
  return run_on(
      std::move(pool),
      query("UPDATE engine.chat_messages SET channel = 'product_qa' WHERE id = $1 AND role = "
            "'user' AND channel IS NULL")
          .bind(user_message_id));
}

asio::awaitable<std::expected<std::uint64_t, Error>> mark_session_read(Pool pool,
                                                                       core::Uuid session_id) {
  return execute_on(
      std::move(pool),
      query("UPDATE engine.chat_messages SET read_at = now() WHERE session_id = $1 AND read_at "
            "IS NULL AND role <> 'user'")
          .bind(session_id));
}

asio::awaitable<std::expected<void, Error>> mark_user_message_consumed(Pool pool,
                                                                       core::Uuid user_message_id) {
  return run_on(
      std::move(pool),
      query("UPDATE engine.chat_messages SET read_at = now() WHERE id = $1 AND role = 'user' AND "
            "read_at IS NULL")
          .bind(user_message_id));
}

asio::awaitable<std::expected<void, Error>>
set_user_input_rewrite(Pool pool, core::Uuid user_message_id, std::string pre_filter_content,
                       std::string filter_model, std::optional<std::string> reason,
                       std::optional<std::string> f_generation_id) {
  std::optional<core::Value> filter_triggers;
  if (reason) {
    const std::string_view trimmed = core::trim(*reason);
    if (!trimmed.empty()) {
      filter_triggers = core::Value{{"reason", trimmed}};
    }
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await run_on(
      std::move(pool),
      query("UPDATE engine.chat_messages SET pre_filter_content = $2, filter_model = $3, "
            "filter_triggers = $4, f_generation_id = $5 WHERE id = $1 AND role = 'user'")
          .bind(user_message_id)
          .bind(pre_filter_content)
          .bind(filter_model)
          .bind(filter_triggers)
          .bind(f_generation_id));
}

asio::awaitable<std::expected<void, Error>>
set_user_llm_failures(Pool pool, core::Uuid user_message_id,
                      std::optional<core::Value> llm_attempts,
                      std::optional<core::Value> gateway_errors) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await run_on(
      std::move(pool),
      query("UPDATE engine.chat_messages SET llm_attempts = $2, gateway_errors = $3 WHERE id = "
            "$1 AND role = 'user'")
          .bind(user_message_id)
          .bind(llm_attempts)
          .bind(gateway_errors));
}

asio::awaitable<std::expected<void, Error>>
set_user_image_vision(Pool pool, core::Uuid user_message_id, core::Value vision,
                      std::string vision_model, std::optional<std::string> generation_id) {
  core::Value patch = core::Value::object();
  patch["vision"] = std::move(vision);
  patch["vision_model"] = std::move(vision_model);
  patch["vision_generation_id"] =
      generation_id ? core::Value(std::move(*generation_id)) : core::Value(nullptr);
  return run_on(
      std::move(pool),
      query("UPDATE engine.chat_messages SET metadata = COALESCE(metadata, '{}'::jsonb) || $2 "
            "WHERE id = $1 AND role = 'user'")
          .bind(user_message_id)
          .bind(patch));
}

asio::awaitable<std::expected<void, Error>> merge_assistant_image_meta(Pool pool,
                                                                       core::Uuid session_id,
                                                                       core::Uuid message_id,
                                                                       core::Value image) {
  core::Value patch = core::Value::object();
  patch["image"] = std::move(image);
  return run_on(
      std::move(pool),
      query("UPDATE engine.chat_messages SET metadata = COALESCE(metadata, '{}'::jsonb) || $3 "
            "WHERE id = $1 AND session_id = $2 AND role = 'assistant'")
          .bind(message_id)
          .bind(session_id)
          .bind(patch));
}

asio::awaitable<std::expected<void, Error>> insert_product_qa_assistant_message(
    Pool pool, core::Uuid session_id, core::Uuid user_message_id, core::Uuid id,
    std::string content, std::optional<std::string> generation_id, bool truncated,
    std::optional<core::Value> llm_attempts, std::optional<core::Value> gateway_errors) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await run_on(
      std::move(pool),
      query("INSERT INTO engine.chat_messages (id, session_id, role, content, user_message_id, "
            "truncated, generation_id, assistant_action_type, channel, llm_attempts, "
            "gateway_errors) VALUES ($1, $2, 'assistant', $3, $4, $5, $6, 'reply', 'product_qa', "
            "$7, $8)")
          .bind(id)
          .bind(session_id)
          .bind(content)
          .bind(user_message_id)
          .bind(truncated)
          .bind(generation_id)
          .bind(llm_attempts)
          .bind(gateway_errors));
}

} // namespace eros::store::repo::chat
