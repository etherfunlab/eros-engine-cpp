// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `ScanStateRepo` (`scan_state.rs`): the relationship scanner's bookkeeping, one
// `engine.relationship_scan_state` row per persona instance.

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>

namespace eros::store::repo::scan_state {

// Pending user turns at which a scan is due without waiting for idleness.
inline constexpr std::int32_t SCAN_K = 20;

// `Bumped`: the new pending count, and whether this turn created the relationship's row.
struct Bumped {
  std::int32_t pending_turns = 0;
  bool created = false;

  bool operator==(const Bumped&) const = default;
};

// `bump`: count one user turn, creating the row on first use with its cursor at the instance's
// newest message older than `user_row_sent_at` (else one microsecond before it); restarts the idle
// window and, when given, replaces the stored time zone. None when the instance's owner is erased.
boost::asio::awaitable<std::expected<std::optional<Bumped>, Error>>
bump(Pool pool, core::Uuid instance_id, core::Timestamp user_row_sent_at,
     std::optional<std::string> user_timezone);

} // namespace eros::store::repo::scan_state
