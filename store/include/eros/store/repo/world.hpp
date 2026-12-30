// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `WorldRepo` (`world.rs`): the world system's enrollment reads, the director's
// scheduling state (`engine.world_states`, one row per owner) and the script fragments
// (`engine.world_memories`). A deployment writes `engine.world_enrollments` and
// `engine.world_worldviews`; the engine reads them.

#include "eros/core/json.hpp"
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
#include <string>
#include <tuple>
#include <type_traits>
#include <vector>

namespace eros::store::repo::world {

// `RosterEntry`: an active persona and its genome's display data.
struct RosterEntry {
  core::Uuid instance_id;
  std::string name;
  std::optional<std::string> tip_personality;
  core::Value art_metadata;

  bool operator==(const RosterEntry&) const = default;
};

std::expected<RosterEntry, Error> from_row(const Row& row, std::type_identity<RosterEntry> type);

// `FragmentInsert`.
struct FragmentInsert {
  core::Uuid instance_id;
  std::string content;
  std::vector<float> embedding;
};

// `PostInsert`.
struct PostInsert {
  core::Uuid instance_id;
  std::string content;
  core::Timestamp scheduled_at;
};

// `WorldviewState`: the owner's custom worldview, none for no row or blank content; the hash its
// last completed round stored; and the worldview row's `updated_at`, none only without a row.
struct WorldviewState {
  std::optional<std::string> custom;
  std::optional<std::string> hash;
  std::optional<core::Timestamp> updated_at;

  bool operator==(const WorldviewState&) const = default;
};

// What `persist_round` writes, upstream's arguments of the same names.
struct WorldRound {
  core::Value seed;
  core::Value digests;
  std::vector<FragmentInsert> fragments;
  // For a town-enabled owner; empty for any other.
  std::vector<PostInsert> posts;
  core::NaiveDate script_date;
  std::uint32_t retention_days = 0;
  std::string worldview_hash;
  // The worldview's hash differs from the one stored: a new era starts.
  bool reset = false;
  // `WorldviewState::updated_at`, read with the worldview this round was generated from.
  std::optional<core::Timestamp> worldview_updated_at;
  // The token `claim_due` gave.
  core::Timestamp claimed_at;
};

// `ensure_states_for_enrollments`: a `world_states` row, with an empty seed and digests, for every
// enrollment without one; the rows inserted.
boost::asio::awaitable<std::expected<std::uint64_t, Error>>
ensure_states_for_enrollments(Pool pool);

// `claim_due`: claim up to `batch` enrolled owners with no claim younger than `stale` that never
// ran, last ran more than `interval` ago, whose worldview changed since, or whose worldview row is
// gone while the stored hash is not `no_worldview_hash` and the owner has an active persona. Each
// with the `claimed_at` just written, the token the functions below take: past `stale` another
// worker's claim replaces it, and the old token matches nothing. In no particular order.
boost::asio::awaitable<std::expected<std::vector<std::tuple<core::Uuid, core::Timestamp>>, Error>>
claim_due(Pool pool, std::chrono::seconds interval, std::chrono::seconds stale, std::int64_t batch,
          std::string no_worldview_hash);

// `release_claim`: give the claim up after a failed round, so that the owner is due again.
boost::asio::awaitable<std::expected<void, Error>> release_claim(Pool pool, core::Uuid owner_uid,
                                                                 core::Timestamp claimed_at);

// `mark_ran`: stamp a round that produced nothing to persist, and release the claim.
boost::asio::awaitable<std::expected<void, Error>> mark_ran(Pool pool, core::Uuid owner_uid,
                                                            core::Timestamp claimed_at);

// `load_seed`: none when no state row exists.
boost::asio::awaitable<std::expected<std::optional<core::Value>, Error>>
load_seed(Pool pool, core::Uuid owner_uid);

// `town_enabled`, `stories_enabled`: the enrollment's flag; false for an owner not enrolled.
boost::asio::awaitable<std::expected<bool, Error>> town_enabled(Pool pool, core::Uuid owner_uid);
boost::asio::awaitable<std::expected<bool, Error>> stories_enabled(Pool pool, core::Uuid owner_uid);

// `worldview_state`: the content is trimmed of ASCII white space only. An owner without a state row
// reads as one with nothing stored.
boost::asio::awaitable<std::expected<WorldviewState, Error>> worldview_state(Pool pool,
                                                                             core::Uuid owner_uid);

// `list_active_roster`: the owner's active personas that have a genome, earliest created first.
boost::asio::awaitable<std::expected<std::vector<RosterEntry>, Error>>
list_active_roster(Pool pool, core::Uuid owner_uid, std::int64_t limit);

// `recent_extracted_memories`: the owner's `k` newest profile-layer memories with a category.
boost::asio::awaitable<std::expected<std::vector<std::string>, Error>>
recent_extracted_memories(Pool pool, core::Uuid owner_uid, std::int64_t k);

// `persist_round`: one director round in one transaction: with `reset`, the purge of the old era;
// the fragments past retention deleted; the fragments and posts inserted; the state row updated and
// its claim released. `RowNotFound`, and nothing written, when the worldview row is no longer the
// one `worldview_updated_at` names or the claim is lost.
boost::asio::awaitable<std::expected<void, Error>> persist_round(Pool pool, core::Uuid owner_uid,
                                                                 WorldRound round);

// `fetch_digest`: the persona's digest; none for an owner not enrolled, or a blank one.
boost::asio::awaitable<std::expected<std::optional<std::string>, Error>>
fetch_digest(Pool pool, core::Uuid owner_uid, core::Uuid instance_id);

// `search_fragments`: the `k` script fragments of one persona nearest to `query_embedding`.
boost::asio::awaitable<std::expected<std::vector<std::string>, Error>>
search_fragments(Pool pool, core::Uuid owner_uid, core::Uuid instance_id,
                 std::vector<float> query_embedding, std::int32_t k);

} // namespace eros::store::repo::world
