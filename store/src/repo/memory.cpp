// SPDX-License-Identifier: MIT
#include "eros/store/repo/memory.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/row_deletion.hpp"
#include "eros/store/repo/session_archive.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::memory {

namespace {

namespace asio = boost::asio;

// The one INSERT behind `upsert` and `upsert_if_live`.
asio::awaitable<std::expected<core::Uuid, Error>>
insert(Connection* connection, MemoryLayer layer, core::Uuid session_id, core::Uuid user_id,
       std::optional<core::Uuid> instance_id, std::string content, std::vector<float> embedding,
       std::optional<std::string> category, std::optional<core::Value> metadata) {
  const std::optional<core::Uuid> resolved_instance =
      layer == MemoryLayer::Profile ? std::nullopt : instance_id;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await query_scalar<core::Uuid>(
      "INSERT INTO engine.companion_memories (session_id, user_id, instance_id, content, "
      "embedding, category, metadata) VALUES ($1, $2, $3, $4, $5::vector, $6, $7) RETURNING id")
      .bind(session_id)
      .bind(user_id)
      .bind(resolved_instance)
      .bind(content)
      .bind(embedding)
      .bind(category)
      .bind(metadata)
      .fetch_one(*connection);
}

} // namespace

std::expected<MemoryRow, Error> from_row(const Row& row, std::type_identity<MemoryRow> /*type*/) {
  RowReader r{row};
  return r.finish(MemoryRow{
      .id = r.get<core::Uuid>("id"),
      .session_id = r.get<core::Uuid>("session_id"),
      .user_id = r.get<core::Uuid>("user_id"),
      .instance_id = r.get<std::optional<core::Uuid>>("instance_id"),
      .content = r.get<std::string>("content"),
      .category = r.get<std::optional<std::string>>("category"),
      .metadata = r.get<std::optional<core::Value>>("metadata"),
      .created_at = r.get<core::Timestamp>("created_at"),
  });
}

std::expected<ProfileMemoryChange, Error>
from_row(const Row& row, std::type_identity<ProfileMemoryChange> /*type*/) {
  RowReader r{row};
  return r.finish(ProfileMemoryChange{
      .id = r.get<core::Uuid>("id"),
      .user_id = r.get<core::Uuid>("user_id"),
      .content = r.get<std::string>("content"),
      .category = r.get<std::string>("category"),
      .metadata = r.get<std::optional<core::Value>>("metadata"),
      .created_at = r.get<core::Timestamp>("created_at"),
  });
}

asio::awaitable<std::expected<core::Uuid, Error>>
upsert(Pool pool, MemoryLayer layer, core::Uuid session_id, core::Uuid user_id,
       std::optional<core::Uuid> instance_id, std::string content, std::vector<float> embedding,
       std::optional<std::string> category, std::optional<core::Value> metadata) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await insert(&**connection, layer, session_id, user_id, instance_id,
                            std::move(content), std::move(embedding), std::move(category),
                            std::move(metadata));
}

asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
upsert_if_live(Pool pool, core::Uuid live_session_id, MemoryLayer layer, core::Uuid session_id,
               core::Uuid user_id, std::optional<core::Uuid> instance_id, std::string content,
               std::vector<float> embedding, std::optional<std::string> category,
               std::optional<core::Value> metadata) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An early return past `begin` returns the connection inside the transaction: the pool closes
  // it and the server rolls the transaction back, as dropping sqlx's `Transaction` does.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto live = co_await session_archive::lock_live_session(**connection, live_session_id);
  if (!live) {
    co_return std::unexpected(std::move(live.error()));
  }
  if (!*live) {
    co_return std::optional<core::Uuid>{};
  }
  auto id =
      co_await insert(&**connection, layer, session_id, user_id, instance_id, std::move(content),
                      std::move(embedding), std::move(category), std::move(metadata));
  if (!id) {
    co_return std::unexpected(std::move(id.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return std::optional<core::Uuid>{*id};
}

asio::awaitable<std::expected<std::vector<MemoryRow>, Error>>
search_profile_grouped(Pool pool, core::Uuid user_id, std::vector<float> query_embedding,
                       std::int32_t k_per_category) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<MemoryRow>(
      "SELECT id, session_id, user_id, instance_id, content, category, metadata, created_at FROM "
      "( SELECT id, session_id, user_id, instance_id, content, category, metadata, embedding, "
      "created_at, ROW_NUMBER() OVER ( PARTITION BY category ORDER BY embedding <=> $2::vector ) "
      "AS rn FROM engine.companion_memories WHERE user_id = $1 AND instance_id IS NULL AND "
      "category IS NOT NULL ) ranked WHERE rn <= $3 ORDER BY category, rn")
      .bind(user_id)
      .bind(query_embedding)
      .bind(std::int64_t{k_per_category})
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::vector<ProfileMemoryChange>, Error>>
list_profile_changes(Pool pool, core::Timestamp since, core::Uuid after_id, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ProfileMemoryChange>(
      "SELECT id, user_id, content, category, metadata, created_at FROM engine.companion_memories "
      "WHERE instance_id IS NULL AND category IS NOT NULL AND (created_at, id) > ($1, $2) ORDER BY "
      "created_at, id LIMIT $3")
      .bind(since)
      .bind(after_id)
      .bind(limit)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::vector<ProfileMemoryChange>, Error>>
list_profile_owned(Pool pool, core::Uuid user_id,
                   std::optional<std::pair<core::Timestamp, core::Uuid>> before,
                   std::int64_t limit) {
  std::optional<core::Timestamp> at;
  std::optional<core::Uuid> id;
  if (before) {
    at = before->first;
    id = before->second;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ProfileMemoryChange>(
      "SELECT id, user_id, content, category, metadata, created_at FROM engine.companion_memories "
      "WHERE user_id = $1 AND instance_id IS NULL AND category IS NOT NULL AND ($2::timestamptz IS "
      "NULL OR (created_at, id) < ($2, $3)) ORDER BY created_at DESC, id DESC LIMIT $4")
      .bind(user_id)
      .bind(at)
      .bind(id)
      .bind(limit)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<bool, Error>> delete_profile_owned(Pool pool, core::Uuid user_id,
                                                                 core::Uuid memory_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto deleted = co_await query("DELETE FROM engine.companion_memories WHERE id = $1 AND user_id = "
                                "$2 AND instance_id IS NULL AND category IS NOT NULL")
                     .bind(memory_id)
                     .bind(user_id)
                     .execute(**connection);
  if (!deleted) {
    co_return std::unexpected(std::move(deleted.error()));
  }
  if (*deleted == 0) {
    auto rolled_back = co_await rollback(**connection);
    if (!rolled_back) {
      co_return std::unexpected(std::move(rolled_back.error()));
    }
    co_return false;
  }
  auto recorded =
      co_await row_deletion::insert_in_tx(**connection, row_deletion::KIND_MEMORY, memory_id);
  if (!recorded) {
    co_return std::unexpected(std::move(recorded.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return true;
}

asio::awaitable<std::expected<std::vector<MemoryRow>, Error>>
search(Pool pool, core::Uuid user_id, std::optional<core::Uuid> instance_id,
       std::vector<float> query_embedding, std::int32_t k) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  if (instance_id) {
    co_return co_await query_as<MemoryRow>(
        "SELECT id, session_id, user_id, instance_id, content, category, metadata, created_at "
        "FROM engine.companion_memories WHERE user_id = $1 AND instance_id = $2 AND content NOT "
        "LIKE $3 ORDER BY embedding <=> $4::vector LIMIT $5")
        .bind(user_id)
        .bind(*instance_id)
        .bind(std::string_view("%\nAI：%"))
        .bind(query_embedding)
        .bind(std::int64_t{k})
        .fetch_all(**connection);
  }
  co_return co_await query_as<MemoryRow>(
      "SELECT id, session_id, user_id, instance_id, content, category, metadata, created_at FROM "
      "engine.companion_memories WHERE user_id = $1 AND instance_id IS NULL ORDER BY embedding "
      "<=> $2::vector LIMIT $3")
      .bind(user_id)
      .bind(query_embedding)
      .bind(std::int64_t{k})
      .fetch_all(**connection);
}

} // namespace eros::store::repo::memory
