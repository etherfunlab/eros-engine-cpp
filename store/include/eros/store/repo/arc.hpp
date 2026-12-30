// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `ArcRepo` (`arc.rs`): the rolling relationship arc, one row per persona instance.

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <string>
#include <type_traits>

namespace eros::store::repo::arc {

// `ArcRow`.
struct ArcRow {
  core::Uuid instance_id;
  // How the relationship began; written once, with the first arc.
  std::string opening;
  std::string arc;
  // The arc before the latest rewrite.
  std::optional<std::string> previous_arc;
  // The `ended_at` of the newest episode the arc has absorbed.
  core::Timestamp folded_through;
  core::Timestamp updated_at;

  bool operator==(const ArcRow&) const = default;
};

std::expected<ArcRow, Error> from_row(const Row& row, std::type_identity<ArcRow> type);

// `load`.
boost::asio::awaitable<std::expected<std::optional<ArcRow>, Error>> load(Pool pool,
                                                                         core::Uuid instance_id);

} // namespace eros::store::repo::arc
