// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `ProfileStateRepo` (`profile_state.rs`): the rebuild bookkeeping of the derived
// profile, one `engine.human_profile_state` row per user.

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <tuple>
#include <type_traits>
#include <vector>

namespace eros::store::repo::profile_state {

// Pending facts at which a rebuild is due without waiting for idleness.
inline constexpr std::int32_t REBUILD_K = 20;
// Consecutive failed rebuilds after which the pending count is dropped.
inline constexpr std::int32_t MAX_REBUILD_FAILURES = 3;

// `ClaimToken`: the `claimed_at` a claim wrote. Every write of a rebuild is guarded on it, so a
// worker whose claim was released or taken over writes and settles nothing.
using ClaimToken = core::Timestamp;

// `ProfileState`.
struct ProfileState {
  core::Uuid user_id;
  std::int32_t pending_facts = 0;
  std::optional<core::Timestamp> last_fact_at;
  std::optional<core::Timestamp> last_rebuilt_at;
  std::int32_t rebuild_failures = 0;
  std::optional<core::Timestamp> claimed_at;
  // A fact was deleted since the last rebuild: the user is due without the idle window.
  bool rebuild_due = false;

  bool operator==(const ProfileState&) const = default;
};

std::expected<ProfileState, Error> from_row(const Row& row, std::type_identity<ProfileState> type);

// `bump`: add `n` to the user's pending facts, creating the row on first use, and restart the idle
// window; the new count. None, with nothing written, for an erased user.
boost::asio::awaitable<std::expected<std::optional<std::int32_t>, Error>>
bump(Pool pool, core::Uuid user_id, std::int32_t n);

// `claim`: take the rebuild of a user with pending facts and no claim younger than `stale`. None
// when there is nothing to take.
boost::asio::awaitable<std::expected<std::optional<ClaimToken>, Error>>
claim(Pool pool, core::Uuid user_id, std::chrono::seconds stale);

// `claim_due`: claim at most `limit` users that are marked due and have not failed since, or whose
// pending facts have waited `idle`. Rows another sweeper has locked are skipped. In no order.
boost::asio::awaitable<std::expected<std::vector<std::tuple<core::Uuid, ClaimToken>>, Error>>
claim_due(Pool pool, std::chrono::seconds idle, std::chrono::seconds stale, std::int64_t limit);

// `refresh_claim`: restart the staleness clock of a claim; its new token. None when `token` is no
// longer the claim or the row is gone.
boost::asio::awaitable<std::expected<std::optional<ClaimToken>, Error>>
refresh_claim(Pool pool, core::Uuid user_id, ClaimToken token);

// `finish_ok`: the counter restarts, the due mark clears and the claim is released. Nothing unless
// `token` is still the claim.
boost::asio::awaitable<std::expected<void, Error>> finish_ok(Pool pool, core::Uuid user_id,
                                                             ClaimToken token);

// `finish_failed`: release the claim and restart the idle window. The failure that reaches
// `MAX_REBUILD_FAILURES` also drops the pending count, the failures and the due mark. Nothing
// unless `token` is still the claim.
boost::asio::awaitable<std::expected<void, Error>> finish_failed(Pool pool, core::Uuid user_id,
                                                                 ClaimToken token);

// `load`.
boost::asio::awaitable<std::expected<std::optional<ProfileState>, Error>> load(Pool pool,
                                                                               core::Uuid user_id);

} // namespace eros::store::repo::profile_state
