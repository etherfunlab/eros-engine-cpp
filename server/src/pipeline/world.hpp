// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/world.rs`: the world director. Each tick claims the owners whose world is
// due and runs one structured round for each: the seed so far, the roster and what the user's
// memories say go in; a new seed, a digest per persona and script fragments (and posts, for a town)
// come out and are stored in one transaction. A failed round gives its claim back and leaves
// nothing. The stories (`story.hpp`) run as the second half of the tick.

#include "app_state.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/error.hpp"
#include "eros/store/repo/world.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace eros::server::pipeline::world {

// The provider's `user` of the director's and the town's calls; no real user has it.
inline constexpr std::string_view WORLD_AUDIT_USER = "11111111-1111-1111-1111-111111111112";
// Personas per world, earliest created first; the stories cap theirs alike.
inline constexpr std::size_t WORLD_ROSTER_CAP = 8;

// The sentence that ties a payload to its world: `under_worldview` as it is when no character of
// the payload carries a `world`, with `clause` in place of its closing `。` when one does, and
// `by_card` for an owner without a custom worldview.
std::string worldview_sentence(bool has_worldview, bool carries_world,
                               std::string_view under_worldview, std::string_view clause,
                               std::string_view by_card);

// The lower-case hex SHA-256 of a worldview, the empty text for an owner without one. A round whose
// hash is not the stored one starts the world anew.
std::string worldview_sha256_hex(std::string_view content);

struct DirectorPersona {
  core::Uuid instance_id;
  std::string digest;
  std::vector<std::string> script_fragments;

  bool operator==(const DirectorPersona&) const = default;
};

// What the director answers. The posts are read one by one, so that a bad one falls alone.
struct DirectorOutput {
  core::Value seed;
  std::vector<DirectorPersona> personas;
  std::vector<core::Value> posts;

  bool operator==(const DirectorOutput&) const = default;
};

// The answer as JSON, whole or its first `{…}` block; none when neither reads.
std::optional<DirectorOutput> parse_director_output(std::string_view raw);

// Each persona's story events since the last round, as category and content.
using RecentLife = std::map<core::Uuid, std::vector<std::tuple<std::string, std::string>>>;

struct DirectorInputs {
  core::Value seed;
  std::vector<store::repo::world::RosterEntry> roster;
  std::vector<std::string> memories;
  bool town = false;
  // None unless the owner's stories are on.
  std::optional<RecentLife> recent_life;
  // Each persona's background under way, rendered.
  std::map<core::Uuid, std::string> backgrounds;
  std::optional<std::string> worldview;
};

// The director's user message: a header, the data as JSON, and the rules that fit it.
std::string director_user_payload(const DirectorInputs& inputs);

// The `response_format` of a round; `posts` only for a town.
core::Value world_director_response_format(bool town);

// The posts of personas in `roster_ids` with content and an RFC 3339 `publish_at`, that clamped
// into the `horizon_hours` from `now`. The others are logged and dropped.
std::vector<store::repo::world::PostInsert>
validate_director_posts(std::span<const core::Value> raw, const std::set<core::Uuid>& roster_ids,
                        core::Timestamp now, std::uint32_t horizon_hours, core::Uuid owner);

// One owner's round, `token` being the claim it holds. On an error nothing was stored, and the
// caller gives the claim back.
boost::asio::awaitable<std::expected<void, std::string>>
direct_world(AppState state, llm::model_config::ResolvedWorldDirector resolved, core::Uuid owner,
             core::Timestamp token);

// The first half of a tick: state rows for new enrollments, a claim of what is due, and a round for
// each. The rounds that ended well.
boost::asio::awaitable<std::expected<std::size_t, store::Error>>
run_round(AppState state, llm::model_config::ResolvedWorldDirector resolved);

// `world::sweeper`: logs why it is off, or runs a tick at once and every `WORLD_TICK_SECS` from
// then on, for as long as the process lives.
void start_sweeper(const boost::asio::any_io_executor& executor, AppState state);

} // namespace eros::server::pipeline::world
