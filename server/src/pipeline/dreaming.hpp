// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/dreaming/mod.rs`, what starts a relationship's scan: counting the turn, with
// the journal row of the pair's first meeting, the inline scan of the turn that brings `SCAN_K`
// pending, and the sweeper of the relationships gone idle.

#include "app_state.hpp"

#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/scan_state.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace eros::server::pipeline::dreaming {

// The `user` the provider sees on a scan's calls, which no live request makes: no user's id.
inline constexpr std::string_view SYSTEM_AUDIT_USER = "11111111-1111-1111-1111-111111111111";

// Counts the user turn `user_message_id` and, on a relationship's first counted turn, journals its
// first meeting, dated in `user_timezone` (UTC without one). None when nothing was counted: the
// session is archived, the owner erased, or a read or write failed, which is logged.
boost::asio::awaitable<std::optional<store::repo::scan_state::Bumped>>
bump_relationship(store::Pool pool, core::Uuid instance_id, core::Uuid user_message_id,
                  std::optional<core::tz::Zone> user_timezone);

// `scan_if_due`: scans inline once a counted turn leaves `SCAN_K` waiting, up to the newest of the
// turn's own rows (`user_message_id` and `produced`, its assistant rows), so that a later turn
// under way is never read by half. The claim reads the count again: one another scan has settled
// since claims nothing. Nothing without `[tasks.dreaming_scan]` or while `DREAMING_DISABLED` is
// set. Runs on a strand.
boost::asio::awaitable<void> scan_if_due(AppState state, core::Uuid instance_id,
                                         store::repo::scan_state::Bumped bumped,
                                         core::Uuid user_message_id,
                                         std::vector<core::Uuid> produced);

// `SweepTally`: journal rows embedded, and the claimed relationships by the outcome of their scan.
struct SweepTally {
  std::size_t embedded = 0;
  std::uint32_t ok = 0;
  std::uint32_t empty = 0;
  std::uint32_t failed = 0;
  // Relationships whose claim was gone, or could not be refreshed, when their turn came.
  std::uint32_t skipped = 0;

  bool operator==(const SweepTally&) const = default;
};

// `sweep_once`: embeds the journal rows that wait for a vector, then claims a batch of the
// relationships gone idle with turns pending and scans each up to now. Each claim is refreshed
// before its scan, so that it does not go stale while the ones before it are scanned. Runs on a
// strand.
boost::asio::awaitable<SweepTally> sweep_once(AppState state);

// `sweeper`: `sweep_once` every `DREAMING_TICK_SECS`, which must not be zero, for a configuration
// with `[tasks.dreaming_scan]`. Never ends. Runs on a strand.
boost::asio::awaitable<void> sweeper(AppState state);

} // namespace eros::server::pipeline::dreaming
