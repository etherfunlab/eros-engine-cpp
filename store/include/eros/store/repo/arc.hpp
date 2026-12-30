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

// `replace_if_live`: store a rewritten arc while the relationship lives (its scan state row
// exists), the arc it replaces moving to `previous_arc`; false when it does not, and nothing is
// written. A delete of the state row that has not committed holds the write until it does. The
// first write needs `opening`, else it is a `Protocol` error; the stored opening is then kept.
boost::asio::awaitable<std::expected<bool, Error>>
replace_if_live(Pool pool, core::Uuid instance_id, std::optional<std::string> opening,
                std::string arc, core::Timestamp folded_through,
                std::optional<std::string> generation_id);

} // namespace eros::store::repo::arc
