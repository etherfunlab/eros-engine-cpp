// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/fact_groups.rs`: the sweeper that embeds the ledger's new facts and puts
// each into the group of an earlier fact it restates.

#include "app_state.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <expected>
#include <string>

namespace eros::server::pipeline::fact_groups {

struct PlaceTally {
  // Unplaced facts read.
  std::size_t read = 0;
  std::size_t joined = 0;
  std::size_t alone = 0;
  // Facts gone or placed elsewhere meanwhile.
  std::size_t skipped = 0;
  // Facts whose placement failed, and the same user's later ones held back behind them. All stay
  // unplaced.
  std::size_t failed = 0;

  bool operator==(const PlaceTally&) const = default;
};

// `place_batch`: the `FACT_GROUPING_BATCH` oldest unplaced facts, embedded in one call and then
// placed one by one. The error is of the read or the call; nothing is placed then. A failed
// placement is logged, and that user's later facts wait, so that a group's first fact is its
// earliest.
boost::asio::awaitable<std::expected<PlaceTally, std::string>> place_batch(AppState state);

// `drain`: one tick's work. Batches follow one another while each came back full, placed something
// and failed nothing; any other would embed the same facts again.
boost::asio::awaitable<PlaceTally> drain(AppState state);

// `sweeper`: `drain` every `FACT_GROUPING_TICK_SECS`, which must not be zero. Never ends.
boost::asio::awaitable<void> sweeper(AppState state);

} // namespace eros::server::pipeline::fact_groups
