// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `MemoryRepo` (`memory.rs`): the pgvector memory layer. The profile layer holds
// cross-persona facts (`instance_id IS NULL`); the relationship layer one user and persona
// instance's memory. A vector parameter is `std::vector<float>`, bound as upstream's
// `format_vector` text.

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::memory {

// `MemoryLayer`.
enum class MemoryLayer : std::uint8_t { Profile, Relationship };

// `MemoryRow`, read by column name.
struct MemoryRow {
  core::Uuid id;
  core::Uuid session_id;
  core::Uuid user_id;
  std::optional<core::Uuid> instance_id;
  std::string content;
  // A classifier tag; none for a raw-turn row.
  std::optional<std::string> category;
  std::optional<core::Value> metadata;
  core::Timestamp created_at;

  bool operator==(const MemoryRow&) const = default;
};

std::expected<MemoryRow, Error> from_row(const Row& row, std::type_identity<MemoryRow> type);

// `ProfileMemoryChange`: an extracted profile row (`instance_id` none, `category` set), read by
// column name.
struct ProfileMemoryChange {
  core::Uuid id;
  core::Uuid user_id;
  std::string content;
  std::string category;
  std::optional<core::Value> metadata;
  core::Timestamp created_at;

  bool operator==(const ProfileMemoryChange&) const = default;
};

std::expected<ProfileMemoryChange, Error> from_row(const Row& row,
                                                   std::type_identity<ProfileMemoryChange> type);

// `upsert`: insert a row, its `instance_id` none for `Profile`.
boost::asio::awaitable<std::expected<core::Uuid, Error>>
upsert(Pool pool, MemoryLayer layer, core::Uuid session_id, core::Uuid user_id,
       std::optional<core::Uuid> instance_id, std::string content, std::vector<float> embedding,
       std::optional<std::string> category, std::optional<core::Value> metadata);

// `upsert_if_live`: insert a row, its `instance_id` none for `Profile`, while `live_session_id`
// is live, checked and written in one transaction holding that session's row. None when the
// session is archived, erased or unknown and nothing was written.
boost::asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
upsert_if_live(Pool pool, core::Uuid live_session_id, MemoryLayer layer, core::Uuid session_id,
               core::Uuid user_id, std::optional<core::Uuid> instance_id, std::string content,
               std::vector<float> embedding, std::optional<std::string> category,
               std::optional<core::Value> metadata);

// `search_profile_grouped`: the user's `k_per_category` profile rows nearest the query in each
// category, ordered by category, then nearness.
boost::asio::awaitable<std::expected<std::vector<MemoryRow>, Error>>
search_profile_grouped(Pool pool, core::Uuid user_id, std::vector<float> query_embedding,
                       std::int32_t k_per_category);

// `list_profile_changes`: at most `limit` extracted profile rows of all users created strictly
// after `(since, after_id)`, in `(created_at, id)` order.
boost::asio::awaitable<std::expected<std::vector<ProfileMemoryChange>, Error>>
list_profile_changes(Pool pool, core::Timestamp since, core::Uuid after_id, std::int64_t limit);

// `list_profile_owned`: at most `limit` of the user's extracted profile rows, newest first by
// `(created_at, id)`, strictly before `before` when given.
boost::asio::awaitable<std::expected<std::vector<ProfileMemoryChange>, Error>>
list_profile_owned(Pool pool, core::Uuid user_id,
                   std::optional<std::pair<core::Timestamp, core::Uuid>> before,
                   std::int64_t limit);

// `delete_profile_owned`: delete one of the user's extracted profile rows and record its tombstone,
// in one transaction. False, with nothing written, when the user has no such row.
boost::asio::awaitable<std::expected<bool, Error>>
delete_profile_owned(Pool pool, core::Uuid user_id, core::Uuid memory_id);

// `search`: the `k` rows nearest the query, of the relationship layer for `instance_id` (legacy
// transcript rows excluded) or of the profile layer without one.
boost::asio::awaitable<std::expected<std::vector<MemoryRow>, Error>>
search(Pool pool, core::Uuid user_id, std::optional<core::Uuid> instance_id,
       std::vector<float> query_embedding, std::int32_t k);

} // namespace eros::store::repo::memory
