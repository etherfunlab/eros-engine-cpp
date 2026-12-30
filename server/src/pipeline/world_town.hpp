// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/world_town.rs`: the town. Every 30 seconds it publishes the posts that are
// due, runs the comment round of each owner whose hour is up and whose town was active, and lets
// the author of a post answer the user's comment. A failure is logged and the tick goes on.

#include "app_state.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/repo/world.hpp"
#include "eros/store/repo/world_town.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::pipeline::world_town {

// Entries taken from one comment round.
inline constexpr std::size_t TOWN_ROUND_COMMENTS_CAP = 12;

// The `comments` of a round's answer, whole or in its first `{…}` block, each still to be read;
// none when neither reads.
std::optional<std::vector<core::Value>> parse_comment_output(std::string_view raw);

// The comment round's user message: the seed, the personas, the posts with their threads, and the
// rules.
std::string comment_round_payload(const core::Value& seed,
                                  std::span<const store::repo::world::RosterEntry> roster,
                                  std::span<const store::repo::world_town::FeedPost> posts,
                                  std::span<const store::repo::world_town::FeedComment> comments,
                                  const std::optional<std::string>& worldview);

// The reply's user message, for the author of `post`; `world` is the one her card names.
std::string reply_payload(const core::Value& seed, const store::repo::world_town::FeedPost& post,
                          std::span<const store::repo::world_town::FeedComment> thread,
                          const std::optional<std::string>& worldview,
                          const std::optional<std::string>& world);

// The `response_format` of a comment round.
core::Value world_comment_response_format();

// One owner's comment round. The round is stamped before anything else, so one that fails is lost
// until the next is due.
boost::asio::awaitable<std::expected<void, std::string>>
run_comment_round(AppState state, llm::model_config::ResolvedWorldComment resolved,
                  core::Uuid owner);

// The author's answer on one post. The day's cap is read before the cooldown is stamped, so a full
// day costs no stamp; one that fails after the stamp waits the cooldown out.
boost::asio::awaitable<std::expected<void, std::string>>
run_reply(AppState state, llm::model_config::ResolvedWorldReply resolved,
          store::repo::world_town::ReplyCandidate candidate);

// One tick: what is due published, then the comment rounds, then the replies, each half without its
// section left out.
boost::asio::awaitable<void>
run_tick(AppState state, std::optional<llm::model_config::ResolvedWorldComment> comment,
         std::optional<llm::model_config::ResolvedWorldReply> reply);

// `world_town::sweeper`: logs why it is off, or runs a tick at once and every 30 seconds from then
// on, for as long as the process lives.
void start_sweeper(const boost::asio::any_io_executor& executor, AppState state);

} // namespace eros::server::pipeline::world_town
