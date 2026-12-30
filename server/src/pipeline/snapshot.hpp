// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/snapshot.rs`: every user's `human_insights` row copied to
// `engine.human_insights_snapshot` on a schedule.

#include "app_state.hpp"

#include <boost/asio/awaitable.hpp>

namespace eros::server::pipeline::snapshot {

// `sweeper`: copies at every time `SNAPSHOT_CRON` names in `SNAPSHOT_TZ`. Ends at once, logged, on
// a schedule that does not parse or names no time to come. Every process that runs it writes its
// own copies.
boost::asio::awaitable<void> sweeper(AppState state);

} // namespace eros::server::pipeline::snapshot
