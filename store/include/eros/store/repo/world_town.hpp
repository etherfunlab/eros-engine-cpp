// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `WorldTownRepo` (`world_town.rs`): the town's posts (`engine.world_posts`), their
// comments (`engine.world_post_comments`), and the claims of the comment rounds and replies. What a
// user sees or writes needs the owner's `town_enabled`; the personas' own activity stays on posts
// of the current worldview's era, those published since `world_states.worldview_set_at`.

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
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::world_town {

// `FeedPost`.
struct FeedPost {
  core::Uuid post_id;
  core::Uuid instance_id;
  std::string author_name;
  std::string content;
  core::Timestamp published_at;

  bool operator==(const FeedPost&) const = default;
};

std::expected<FeedPost, Error> from_row(const Row& row, std::type_identity<FeedPost> type);

// `FeedComment`: the author is none for the user's own.
struct FeedComment {
  core::Uuid comment_id;
  core::Uuid post_id;
  std::optional<core::Uuid> author_instance_id;
  std::optional<std::string> author_name;
  std::string content;
  core::Timestamp created_at;

  bool operator==(const FeedComment&) const = default;
};

std::expected<FeedComment, Error> from_row(const Row& row, std::type_identity<FeedComment> type);

// `ReplyCandidate`: a post whose author may answer the user's comment.
struct ReplyCandidate {
  core::Uuid post_id;
  core::Uuid owner_uid;
  core::Uuid author_instance_id;

  bool operator==(const ReplyCandidate&) const = default;
};

std::expected<ReplyCandidate, Error> from_row(const Row& row,
                                              std::type_identity<ReplyCandidate> type);

// `publish_due`: publish every due post of a town-enabled owner; the posts published.
boost::asio::awaitable<std::expected<std::uint64_t, Error>> publish_due(Pool pool);

// `feed_page`: one page of the owner's published posts, newest first, after `cursor` (the last
// post's `published_at` and id). Empty for an owner whose town is off.
boost::asio::awaitable<std::expected<std::vector<FeedPost>, Error>>
feed_page(Pool pool, core::Uuid owner_uid, std::int64_t limit,
          std::optional<std::pair<core::Timestamp, core::Uuid>> cursor);

// `round_posts`: the newest posts a comment round reads, those of the current era; none before the
// first round that set one.
boost::asio::awaitable<std::expected<std::vector<FeedPost>, Error>>
round_posts(Pool pool, core::Uuid owner_uid, std::int64_t limit);

// `list_comments_for_posts`: every comment on the posts, grouped by post, oldest first.
boost::asio::awaitable<std::expected<std::vector<FeedComment>, Error>>
list_comments_for_posts(Pool pool, std::vector<core::Uuid> post_ids);

// `insert_user_comment`: none when the post is not a published one of this owner's town.
boost::asio::awaitable<std::expected<std::optional<FeedComment>, Error>>
insert_user_comment(Pool pool, core::Uuid owner_uid, core::Uuid post_id, std::string content);

// `list_round_candidates`: town-enabled owners whose last comment round is more than `round` ago.
// `claim_comment_round` is the claim.
boost::asio::awaitable<std::expected<std::vector<core::Uuid>, Error>>
list_round_candidates(Pool pool, std::chrono::duration<double> round);

// `claim_comment_round`: stamp the owner's comment round if it is still due. None when it is not
// due or another worker took it; else the stamp before, itself none for the first round.
boost::asio::awaitable<std::expected<std::optional<std::optional<core::Timestamp>>, Error>>
claim_comment_round(Pool pool, core::Uuid owner_uid, std::chrono::duration<double> round);

// `has_town_activity_since`: whether a post was published or the user commented after `since`, or
// ever without one.
boost::asio::awaitable<std::expected<bool, Error>>
has_town_activity_since(Pool pool, core::Uuid owner_uid, std::optional<core::Timestamp> since);

// `insert_round_comment`: a persona's comment of an hourly round. False, and nothing written,
// unless the post is a published one of the owner's in the current era and the author is one of the
// owner's active personas, not the post's own.
boost::asio::awaitable<std::expected<bool, Error>>
insert_round_comment(Pool pool, core::Uuid owner_uid, core::Uuid post_id,
                     core::Uuid author_instance_id, std::string content);

// `list_reply_candidates`: posts whose newest user comment is older than `debounce` and younger
// than `window`, with no persona's comment after it, not replied to within `cooldown`; at most one
// per owner and `limit` in all, the longest-waiting first.
boost::asio::awaitable<std::expected<std::vector<ReplyCandidate>, Error>>
list_reply_candidates(Pool pool, std::chrono::duration<double> window,
                      std::chrono::duration<double> debounce,
                      std::chrono::duration<double> cooldown, std::int64_t limit);

// `count_replies_today`: the owner's `reply` comments of this UTC day.
boost::asio::awaitable<std::expected<std::int64_t, Error>>
count_replies_today(Pool pool, core::Uuid owner_uid);

// `claim_reply_cooldown`: stamp the post's reply if `cooldown` has passed since the last one; true
// for the one caller that owns the reply.
boost::asio::awaitable<std::expected<bool, Error>>
claim_reply_cooldown(Pool pool, core::Uuid post_id, std::chrono::duration<double> cooldown);

// `insert_reply_comment`: the author's reply. False, and nothing written, when the post is no
// longer of the current era.
boost::asio::awaitable<std::expected<bool, Error>>
insert_reply_comment(Pool pool, core::Uuid post_id, core::Uuid author_instance_id,
                     std::string content);

// `get_post`: one published post.
boost::asio::awaitable<std::expected<std::optional<FeedPost>, Error>> get_post(Pool pool,
                                                                               core::Uuid post_id);

} // namespace eros::store::repo::world_town
