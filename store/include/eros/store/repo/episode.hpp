// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `EpisodeRepo` (`episode.rs`): relationship episodes, one short summary per scanned
// stretch of chat or per settled date.

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace eros::store::repo::episode {

// Characters an episode summary keeps; the rest is cut on write.
inline constexpr std::size_t EPISODE_MAX_CHARS = 400;

// `ScanRow`: one chat row as the scanner reads it.
struct ScanRow {
  core::Uuid message_id;
  core::Uuid session_id;
  std::string role;
  std::string content;
  std::optional<std::string> channel;
  core::Timestamp sent_at;
  // `{}` when the row carries none.
  core::Value metadata;

  bool operator==(const ScanRow&) const = default;
};

std::expected<ScanRow, Error> from_row(const Row& row, std::type_identity<ScanRow> type);

// `EpisodeRow`.
struct EpisodeRow {
  core::Uuid id;
  core::Uuid instance_id;
  std::string summary;
  core::Timestamp started_at;
  core::Timestamp ended_at;
  std::optional<core::Uuid> first_message_id;
  std::optional<core::Uuid> last_message_id;
  // Whether the arc has absorbed the episode.
  bool folded = false;
  std::optional<std::string> generation_id;
  core::Timestamp created_at;

  bool operator==(const EpisodeRow&) const = default;
};

std::expected<EpisodeRow, Error> from_row(const Row& row, std::type_identity<EpisodeRow> type);

// `EpisodeInsert`.
struct EpisodeInsert {
  core::Uuid instance_id;
  std::string summary;
  core::Timestamp started_at;
  core::Timestamp ended_at;
  std::optional<core::Uuid> first_message_id;
  std::optional<core::Uuid> last_message_id;
  std::optional<std::string> generation_id;
};

// `one_line`: `s` with its line breaks as spaces, runs of spaces closed up and the ends trimmed.
std::string one_line(std::string_view s);

// `read_segment`: the relationship's chat rows in `(after, bound]`, oldest first, at most `limit`,
// across its live text sessions and, with `include_voice`, its voice ones; product Q&A rows never
// count.
boost::asio::awaitable<std::expected<std::vector<ScanRow>, Error>>
read_segment(Pool pool, core::Uuid instance_id, core::Timestamp after, core::Timestamp bound,
             bool include_voice, std::int64_t limit);

// `insert_if_claimed`: store an episode, its summary on one line and cut to `EPISODE_MAX_CHARS`,
// while the relationship's scan claim is live; none when nothing was inserted.
boost::asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
insert_if_claimed(Pool pool, EpisodeInsert e);

// `insert_in_tx`: store an episode, cut the same way, with no claim to hold, inside the caller's
// transaction, which it neither begins nor commits. The connection must outlive the returned
// operation.
boost::asio::awaitable<std::expected<core::Uuid, Error>> insert_in_tx(Connection& connection,
                                                                      EpisodeInsert e);

// `recent`: the newest `n` episodes by `ended_at`, oldest first.
boost::asio::awaitable<std::expected<std::vector<EpisodeRow>, Error>>
recent(Pool pool, core::Uuid instance_id, std::int64_t n);

// `unfolded`: the episodes the arc has not absorbed yet, oldest first.
boost::asio::awaitable<std::expected<std::vector<EpisodeRow>, Error>>
unfolded(Pool pool, core::Uuid instance_id);

// `mark_folded`: the arc has absorbed these episodes.
boost::asio::awaitable<std::expected<void, Error>> mark_folded(Pool pool,
                                                               std::vector<core::Uuid> ids);

} // namespace eros::store::repo::episode
