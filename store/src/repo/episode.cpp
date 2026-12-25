// SPDX-License-Identifier: MIT
#include "eros/store/repo/episode.hpp"

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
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
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::episode {

namespace {

namespace asio = boost::asio;

constexpr std::string_view COLUMNS = "id, instance_id, summary, started_at, ended_at, "
                                     "first_message_id, last_message_id, folded, generation_id, "
                                     "created_at";

// `s.chars().take(n).collect()`.
std::string take_chars(std::string_view s, std::size_t n) {
  std::size_t pos = 0;
  for (std::size_t i = 0; i < n && pos < s.size(); ++i) {
    core::next_char(s, pos);
  }
  return std::string{s.substr(0, pos)};
}

// The one INSERT behind every episode write. With `claimed_only` the row is written only while the
// relationship's scan claim is live.
asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
insert_row(Connection* connection, EpisodeInsert e, bool claimed_only) {
  const std::string summary = take_chars(one_line(e.summary), EPISODE_MAX_CHARS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await query_scalar<core::Uuid>(
      "INSERT INTO engine.relationship_episodes (instance_id, summary, started_at, ended_at, "
      "first_message_id, last_message_id, generation_id) SELECT $1::uuid, $2::text, "
      "$3::timestamptz, $4::timestamptz, $5::uuid, $6::uuid, $7::text WHERE NOT $8::bool OR EXISTS "
      "(SELECT 1 FROM engine.relationship_scan_state WHERE instance_id = $1 AND claimed_at IS NOT "
      "NULL FOR KEY SHARE) RETURNING id")
      .bind(e.instance_id)
      .bind(summary)
      .bind(e.started_at)
      .bind(e.ended_at)
      .bind(e.first_message_id)
      .bind(e.last_message_id)
      .bind(e.generation_id)
      .bind(claimed_only)
      .fetch_optional(*connection);
}

asio::awaitable<std::expected<core::Uuid, Error>> insert_unclaimed(Connection* connection,
                                                                   EpisodeInsert e) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto id = co_await insert_row(connection, std::move(e), false);
  if (!id) {
    co_return std::unexpected(std::move(id.error()));
  }
  if (!*id) {
    co_return std::unexpected(Error{.kind = ErrorKind::RowNotFound, .message = {}});
  }
  co_return **id;
}

} // namespace

std::expected<EpisodeRow, Error> from_row(const Row& row, std::type_identity<EpisodeRow> /*type*/) {
  RowReader r{row};
  return r.finish(EpisodeRow{
      .id = r.get<core::Uuid>("id"),
      .instance_id = r.get<core::Uuid>("instance_id"),
      .summary = r.get<std::string>("summary"),
      .started_at = r.get<core::Timestamp>("started_at"),
      .ended_at = r.get<core::Timestamp>("ended_at"),
      .first_message_id = r.get<std::optional<core::Uuid>>("first_message_id"),
      .last_message_id = r.get<std::optional<core::Uuid>>("last_message_id"),
      .folded = r.get<bool>("folded"),
      .generation_id = r.get<std::optional<std::string>>("generation_id"),
      .created_at = r.get<core::Timestamp>("created_at"),
  });
}

std::expected<ScanRow, Error> from_row(const Row& row, std::type_identity<ScanRow> /*type*/) {
  RowReader r{row};
  return r.finish(ScanRow{
      .message_id = r.get<core::Uuid>("message_id"),
      .session_id = r.get<core::Uuid>("session_id"),
      .role = r.get<std::string>("role"),
      .content = r.get<std::string>("content"),
      .channel = r.get<std::optional<std::string>>("channel"),
      .sent_at = r.get<core::Timestamp>("sent_at"),
      .metadata = r.get<core::Value>("metadata"),
  });
}

std::string one_line(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  // Bytes stand for characters here: a space or a line break is no part of a longer sequence.
  for (const char byte : s) {
    const char c = byte == '\n' || byte == '\r' ? ' ' : byte;
    if (c != ' ' || !out.ends_with(' ')) {
      out.push_back(c);
    }
  }
  return std::string{core::trim(out)};
}

asio::awaitable<std::expected<std::vector<ScanRow>, Error>>
read_segment(Pool pool, core::Uuid instance_id, core::Timestamp after, core::Timestamp bound,
             bool include_voice, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ScanRow>(
      "SELECT m.id AS message_id, m.session_id, m.role, m.content, m.channel, m.sent_at, "
      "COALESCE(m.metadata, '{}'::jsonb) AS metadata FROM engine.chat_messages m JOIN "
      "engine.chat_sessions s ON s.id = m.session_id WHERE s.instance_id = $1 AND NOT s.archived "
      "AND s.channel IN ('text', 'voice') AND ($4 OR s.channel = 'text') AND m.role IN ('user', "
      "'assistant') AND (m.channel IS NULL OR m.channel = 'voice') AND m.sent_at > $2 AND "
      "m.sent_at <= $3 ORDER BY m.sent_at, m.id LIMIT $5")
      .bind(instance_id)
      .bind(after)
      .bind(bound)
      .bind(include_voice)
      .bind(limit)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
insert_if_claimed(Pool pool, EpisodeInsert e) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await insert_row(&**connection, std::move(e), true);
}

asio::awaitable<std::expected<core::Uuid, Error>> insert_in_tx(Connection& connection,
                                                               EpisodeInsert e) {
  return insert_unclaimed(&connection, std::move(e));
}

asio::awaitable<std::expected<std::vector<EpisodeRow>, Error>>
recent(Pool pool, core::Uuid instance_id, std::int64_t n) {
  std::string sql = std::format("SELECT {} FROM engine.relationship_episodes WHERE instance_id = "
                                "$1 ORDER BY ended_at DESC, id DESC LIMIT $2",
                                COLUMNS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows = co_await query_as<EpisodeRow>(std::move(sql))
                  .bind(instance_id)
                  .bind(n)
                  .fetch_all(**connection);
  if (rows) {
    std::ranges::reverse(*rows);
  }
  co_return rows;
}

asio::awaitable<std::expected<std::vector<EpisodeRow>, Error>> unfolded(Pool pool,
                                                                        core::Uuid instance_id) {
  std::string sql = std::format("SELECT {} FROM engine.relationship_episodes WHERE instance_id = "
                                "$1 AND NOT folded ORDER BY ended_at, id",
                                COLUMNS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<EpisodeRow>(std::move(sql)).bind(instance_id).fetch_all(**connection);
}

asio::awaitable<std::expected<void, Error>> mark_folded(Pool pool, std::vector<core::Uuid> ids) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto folded =
      co_await query("UPDATE engine.relationship_episodes SET folded = true WHERE id = ANY($1)")
          .bind(ids)
          .execute(**connection);
  if (!folded) {
    co_return std::unexpected(std::move(folded.error()));
  }
  co_return std::expected<void, Error>{};
}

} // namespace eros::store::repo::episode
