// SPDX-License-Identifier: MIT
#include "eros/store/repo/chat.hpp"

#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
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

// The `ChatMessageSlim` projection.
constexpr std::string_view SLIM_COLUMNS =
    "id, role, content, sent_at, client_msg_id, channel, read_at, reaction, reacted_at, "
    "(metadata->'image' IS NOT NULL) AS image, metadata->>'reply_to_message_id' AS "
    "reply_to_message_id, metadata->'action' AS action, metadata->>'proactive' AS "
    "proactive, user_message_id, speaker_session_id";

// The row `id` of the session.
asio::awaitable<std::expected<std::optional<ChatMessageSlim>, Error>>
slim_row_in_session(Connection* connection, core::Uuid session_id, core::Uuid id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await query_as<ChatMessageSlim>(
      std::format("SELECT {} FROM engine.chat_messages WHERE id = $1 AND session_id = $2",
                  SLIM_COLUMNS))
      .bind(id)
      .bind(session_id)
      .fetch_optional(*connection);
}

// Up to `limit` rows strictly older than the anchor by `(sent_at, id)`, oldest first. The redundant
// `sent_at <=` bound starts the `(session_id, sent_at DESC)` index scan at the anchor.
asio::awaitable<std::expected<std::vector<ChatMessageSlim>, Error>>
slim_older_than(Connection* connection, core::Uuid session_id, core::Timestamp anchor_sent_at,
                core::Uuid anchor_id, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto rows =
      co_await query_as<ChatMessageSlim>(
          std::format(
              "SELECT {} FROM engine.chat_messages WHERE session_id = $1 AND sent_at <= $2 AND "
              "(sent_at, id) < ($2, $3) ORDER BY sent_at DESC, id DESC LIMIT $4",
              SLIM_COLUMNS))
          .bind(session_id)
          .bind(anchor_sent_at)
          .bind(anchor_id)
          .bind(limit)
          .fetch_all(*connection);
  if (rows) {
    std::ranges::reverse(*rows);
  }
  co_return rows;
}

// Up to `limit` rows strictly newer than the anchor by `(sent_at, id)`, oldest first.
asio::awaitable<std::expected<std::vector<ChatMessageSlim>, Error>>
slim_newer_than(Connection* connection, core::Uuid session_id, core::Timestamp anchor_sent_at,
                core::Uuid anchor_id, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await query_as<ChatMessageSlim>(
      std::format("SELECT {} FROM engine.chat_messages WHERE session_id = $1 AND sent_at >= $2 AND "
                  "(sent_at, id) > ($2, $3) ORDER BY sent_at, id LIMIT $4",
                  SLIM_COLUMNS))
      .bind(session_id)
      .bind(anchor_sent_at)
      .bind(anchor_id)
      .bind(limit)
      .fetch_all(*connection);
}

} // namespace

std::expected<ChatMessageSlim, Error> from_row(const Row& row,
                                               std::type_identity<ChatMessageSlim> /*type*/) {
  RowReader r{row};
  return r.finish(ChatMessageSlim{
      .id = r.get<core::Uuid>("id"),
      .role = r.get<std::string>("role"),
      .content = r.get<std::string>("content"),
      .sent_at = r.get<core::Timestamp>("sent_at"),
      .client_msg_id = r.get<std::optional<std::string>>("client_msg_id"),
      .channel = r.get<std::optional<std::string>>("channel"),
      .read_at = r.get<std::optional<core::Timestamp>>("read_at"),
      .reaction = r.get<std::optional<std::string>>("reaction"),
      .reacted_at = r.get<std::optional<core::Timestamp>>("reacted_at"),
      .image = r.get<bool>("image"),
      .reply_to_message_id = r.get<std::optional<std::string>>("reply_to_message_id"),
      .action = r.get<std::optional<core::Value>>("action"),
      .proactive = r.get<std::optional<std::string>>("proactive"),
      .user_message_id = r.get<std::optional<core::Uuid>>("user_message_id"),
      .speaker_session_id = r.get<std::optional<core::Uuid>>("speaker_session_id"),
  });
}

asio::awaitable<std::expected<std::vector<ChatMessage>, Error>>
history_through(Pool pool, core::Uuid session_id, core::Timestamp at, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows =
      co_await query_as<ChatMessage>(
          "SELECT * FROM engine.chat_messages WHERE session_id = $1 AND sent_at <= $2 ORDER BY "
          "sent_at DESC, id DESC LIMIT $3")
          .bind(session_id)
          .bind(at)
          .bind(limit)
          .fetch_all(**connection);
  if (rows) {
    std::ranges::reverse(*rows);
  }
  co_return rows;
}

asio::awaitable<std::expected<std::vector<ChatMessage>, Error>>
group_history_for_turn(Pool pool, core::Uuid group_session_id, core::Uuid anchor_id,
                       std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ChatMessage>(
      "WITH a AS (SELECT sent_at, id FROM engine.chat_messages WHERE id = $2 AND "
      "session_id = $1) SELECT * FROM ( (SELECT m.* FROM engine.chat_messages m, a WHERE "
      "m.session_id = $1 AND (m.sent_at, m.id) <= (a.sent_at, a.id) ORDER BY m.sent_at "
      "DESC, m.id DESC LIMIT $3) UNION ALL (SELECT m.* FROM engine.chat_messages m, a "
      "WHERE m.session_id = $1 AND m.user_message_id = $2 AND m.role = 'assistant' AND "
      "(m.sent_at, m.id) > (a.sent_at, a.id)) ) t ORDER BY t.sent_at, t.id")
      .bind(group_session_id)
      .bind(anchor_id)
      .bind(limit)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::optional<NeedsRating>, Error>>
latest_needs(Pool pool, core::Uuid instance_id, std::optional<core::Uuid> before) {
  using Rated = std::tuple<core::Value, core::Timestamp, std::optional<core::Timestamp>>;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row =
      co_await query_as<Rated>(
          "SELECT m.needs, m.sent_at, (SELECT a.sent_at FROM engine.chat_messages a WHERE a.id "
          "= $2) FROM engine.chat_sessions s CROSS JOIN LATERAL ( SELECT c.metadata -> 'needs' "
          "AS needs, c.sent_at, c.id FROM engine.chat_messages c WHERE c.session_id = s.id AND "
          "c.role = 'user' AND c.metadata ? 'needs' AND ($2::uuid IS NULL OR (c.sent_at, c.id) "
          "< (SELECT a.sent_at, a.id FROM engine.chat_messages a WHERE a.id = $2)) ORDER BY "
          "c.sent_at DESC, c.id DESC LIMIT 1 ) m WHERE s.instance_id = $1 ORDER BY m.sent_at "
          "DESC, m.id DESC LIMIT 1")
          .bind(instance_id)
          .bind(before)
          .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return std::optional<NeedsRating>{};
  }
  const auto& [needs, rated_at, anchor_at] = **row;
  // `serde_json::from_value(v).ok()`.
  try {
    co_return std::optional<NeedsRating>{NeedsRating{
        .needs = core::Json(needs).get<core::Needs>(),
        .rated_at = rated_at,
        .anchor_at = anchor_at,
    }};
  } catch (const core::Json::exception&) {
    co_return std::optional<NeedsRating>{};
  }
}

asio::awaitable<std::expected<std::vector<ChatMessageSlim>, Error>>
history_slim(Pool pool, core::Uuid session_id, std::int64_t limit, std::int64_t offset) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows =
      co_await query_as<ChatMessageSlim>(
          std::format(
              "SELECT {} FROM engine.chat_messages WHERE session_id = $1 ORDER BY sent_at DESC, id "
              "DESC LIMIT $2 OFFSET $3",
              SLIM_COLUMNS))
          .bind(session_id)
          .bind(limit)
          .bind(offset)
          .fetch_all(**connection);
  if (rows) {
    std::ranges::reverse(*rows);
  }
  co_return rows;
}

asio::awaitable<std::expected<std::optional<std::vector<ChatMessageSlim>>, Error>>
history_slim_before(Pool pool, core::Uuid session_id, core::Uuid before, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto anchor = co_await slim_row_in_session(&**connection, session_id, before);
  if (!anchor) {
    co_return std::unexpected(std::move(anchor.error()));
  }
  if (!*anchor) {
    co_return std::optional<std::vector<ChatMessageSlim>>{};
  }
  co_return co_await slim_older_than(&**connection, session_id, (*anchor)->sent_at, (*anchor)->id,
                                     limit);
}

asio::awaitable<std::expected<std::optional<std::vector<ChatMessageSlim>>, Error>>
history_slim_after(Pool pool, core::Uuid session_id, core::Uuid after, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto anchor = co_await slim_row_in_session(&**connection, session_id, after);
  if (!anchor) {
    co_return std::unexpected(std::move(anchor.error()));
  }
  if (!*anchor) {
    co_return std::optional<std::vector<ChatMessageSlim>>{};
  }
  co_return co_await slim_newer_than(&**connection, session_id, (*anchor)->sent_at, (*anchor)->id,
                                     limit);
}

asio::awaitable<std::expected<std::optional<std::vector<ChatMessageSlim>>, Error>>
history_slim_around(Pool pool, core::Uuid session_id, core::Uuid around, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto anchor = co_await slim_row_in_session(&**connection, session_id, around);
  if (!anchor) {
    co_return std::unexpected(std::move(anchor.error()));
  }
  if (!*anchor) {
    co_return std::optional<std::vector<ChatMessageSlim>>{};
  }
  const core::Timestamp sent_at = (*anchor)->sent_at;
  const std::int64_t older = (limit - 1) / 2;
  auto rows = co_await slim_older_than(&**connection, session_id, sent_at, around, older);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  auto newer =
      co_await slim_newer_than(&**connection, session_id, sent_at, around, limit - 1 - older);
  if (!newer) {
    co_return std::unexpected(std::move(newer.error()));
  }
  rows->push_back(std::move(**anchor));
  std::ranges::move(*newer, std::back_inserter(*rows));
  co_return std::optional{std::move(*rows)};
}

asio::awaitable<std::expected<std::vector<ChatSession>, Error>> list_sessions(Pool pool,
                                                                              core::Uuid user_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ChatSession>(
      "SELECT * FROM engine.chat_sessions WHERE user_id = $1 AND NOT archived AND channel "
      "NOT IN ('group', 'activity') ORDER BY last_active_at DESC")
      .bind(user_id)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::vector<std::pair<std::string, std::string>>, Error>>
recent_product_qa_pairs(Pool pool, core::Uuid session_id, core::Uuid message_id,
                        std::uint8_t limit) {
  using Pairs = std::vector<std::pair<std::string, std::string>>;
  const std::int64_t fetch_n = (std::int64_t{limit} * 2) + 2;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows =
      co_await query_as<std::tuple<std::string, std::string>>(
          "SELECT role, content FROM engine.chat_messages WHERE session_id = $1 AND sent_at < "
          "(SELECT sent_at FROM engine.chat_messages WHERE id = $2) AND truncated = FALSE AND "
          "channel = 'product_qa' AND role IN ('user', 'assistant') ORDER BY sent_at DESC "
          "LIMIT $3")
          .bind(session_id)
          .bind(message_id)
          .bind(fetch_n)
          .fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::ranges::reverse(*rows);
  Pairs pairs;
  std::size_t i = 0;
  while (i + 1 < rows->size()) {
    auto& [role_a, content_a] = (*rows)[i];
    auto& [role_b, content_b] = (*rows)[i + 1];
    if (role_a == "user" && role_b == "assistant") {
      pairs.emplace_back(std::move(content_a), std::move(content_b));
      i += 2;
    } else {
      i += 1;
    }
  }
  if (pairs.size() > limit) {
    pairs.erase(pairs.begin(), pairs.end() - limit);
  }
  co_return pairs;
}

asio::awaitable<std::expected<bool, Error>> strip_accepted_between(Pool pool,
                                                                   core::Uuid instance_id,
                                                                   core::Timestamp since,
                                                                   core::Timestamp by) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<bool>(
      "SELECT EXISTS (SELECT 1 FROM engine.chat_messages m WHERE m.session_id IN (SELECT "
      "s.id FROM engine.chat_sessions s WHERE s.instance_id = $1) AND m.role = 'user' AND "
      "m.sent_at >= $2 AND m.sent_at <= $3 AND m.metadata -> 'action' ->> 'type' IN "
      "('ask_strip', 'strip') AND m.metadata -> 'action' ->> 'response' = 'accept')")
      .bind(instance_id)
      .bind(since)
      .bind(by)
      .fetch_one(**connection);
}

} // namespace eros::store::repo::chat
