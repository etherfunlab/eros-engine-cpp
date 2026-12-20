// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `EpisodeRepo` (`episode.rs`): relationship episodes, one short summary per scanned
// stretch of chat or per settled date.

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
#include <vector>

namespace eros::store::repo::episode {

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

// `recent`: the newest `n` episodes by `ended_at`, oldest first.
boost::asio::awaitable<std::expected<std::vector<EpisodeRow>, Error>>
recent(Pool pool, core::Uuid instance_id, std::int64_t n);

} // namespace eros::store::repo::episode
