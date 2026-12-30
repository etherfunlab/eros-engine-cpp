// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/profile_rebuild.rs`: a user's `human_insights` row written anew from the
// whole fact ledger, never from its last value, and the sweeper that rebuilds users whose new facts
// have sat idle.

#include "app_state.hpp"

#include "eros/core/uuid.hpp"
#include "eros/store/repo/human_fact.hpp"
#include "eros/store/repo/profile_state.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace eros::server::pipeline::profile_rebuild {

// The rendered ledger's limit in characters.
inline constexpr std::size_t LEDGER_BUDGET_CHARS = 16'000;

// The `user` the provider sees on a rebuild's call: no user's id, so that the calls can be told
// apart from those of the other background work.
inline constexpr std::string_view PROFILE_REBUILD_AUDIT_USER =
    "11111111-1111-1111-1111-111111111114";

// `RebuildOutcome`: the profile was replaced; there was nothing to write, or the claim was gone; or
// there was no usable answer or a write failed, and the profile is as it was.
enum class RebuildOutcome : std::uint8_t { Ok, Empty, Failed };

// `render_ledger`: `## domain` groups of one line per fact. Facts go in by occurrences, then by
// when they were last seen, the first that would exceed `budget` characters ending the walk;
// groups stand in the order of their first fact.
std::string render_ledger(std::span<const store::repo::human_fact::HumanFactRow> rows,
                          std::size_t budget);

// `rebuild_user`: rebuilds the profile of a user the caller holds the claim `token` on, and
// releases the claim. Once `token` is no longer the claim, nothing is written or settled and the
// outcome is `Empty`. Runs on a strand.
boost::asio::awaitable<RebuildOutcome> rebuild_user(AppState state, core::Uuid user_id,
                                                    store::repo::profile_state::ClaimToken token);

struct RebuildTally {
  std::uint32_t ok = 0;
  std::uint32_t empty = 0;
  std::uint32_t failed = 0;
  // Users whose claim was gone, or could not be refreshed, when their turn came.
  std::uint32_t skipped = 0;

  bool operator==(const RebuildTally&) const = default;
};

// `rebuild_claimed`: the users of one claimed batch, one after another. Each claim is refreshed
// before its rebuild, so that it does not go stale while the users before it are rebuilt.
boost::asio::awaitable<RebuildTally> rebuild_claimed(
    AppState state,
    std::vector<std::tuple<core::Uuid, store::repo::profile_state::ClaimToken>> claimed);

// `sweeper`: every `PROFILE_REBUILD_TICK_SECS`, which must not be zero, claims the users that are
// due and rebuilds them. Never ends. Runs on a strand.
boost::asio::awaitable<void> sweeper(AppState state);

} // namespace eros::server::pipeline::profile_rebuild
