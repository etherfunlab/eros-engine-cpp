// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/dreaming/mod.rs`, what a turn runs of it: counting the turn toward its
// relationship's scan, with the journal row of the pair's first meeting. The scan and its sweeper
// are stage 5's.

#include "app_state.hpp"

#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/scan_state.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>

namespace eros::server::pipeline::dreaming {

// Counts the user turn `user_message_id` and, on a relationship's first counted turn, journals its
// first meeting, dated in `user_timezone` (UTC without one). None when nothing was counted: the
// session is archived, the owner erased, or a read or write failed, which is logged.
boost::asio::awaitable<std::optional<store::repo::scan_state::Bumped>>
bump_relationship(store::Pool pool, core::Uuid instance_id, core::Uuid user_message_id,
                  std::optional<core::tz::Zone> user_timezone);

// The scan of a relationship with `SCAN_K` turns waiting: off without `[tasks.dreaming_scan]` or
// while `DREAMING_DISABLED` is set.
void scan_if_due(const AppState& state, core::Uuid instance_id,
                 const store::repo::scan_state::Bumped& bumped);

} // namespace eros::server::pipeline::dreaming
