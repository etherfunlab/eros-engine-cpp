// SPDX-License-Identifier: MIT
#include "eros/store/repo/world_town.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/pool.hpp"
#include "support/await.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace town = eros::store::repo::world_town;
using eros::core::Timestamp;
using eros::core::Uuid;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::commit_once_waited_on;
using eros::store::testing::hold;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::ok;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

constexpr std::chrono::seconds HOUR{3600};
constexpr std::chrono::seconds MINUTE{60};
constexpr std::chrono::seconds TEN_MIN{600};

constexpr std::string_view C1 = "00000000-0000-0000-0000-0000000000c1";
constexpr std::string_view C2 = "00000000-0000-0000-0000-0000000000c2";
constexpr std::string_view B1 = "00000000-0000-0000-0000-0000000000b1";
constexpr std::string_view B2 = "00000000-0000-0000-0000-0000000000b2";
// A second persona of `...c1`, and one of theirs that is archived.
constexpr std::string_view B3 = "00000000-0000-0000-0000-0000000000b3";
constexpr std::string_view B4 = "00000000-0000-0000-0000-0000000000b4";

// Both owners' towns are on, in an era that began a day ago; no post yet.
constexpr std::string_view TOWN = R"(
INSERT INTO engine.persona_genomes (id, name, system_prompt) VALUES
  ('00000000-0000-0000-0000-0000000000a3', 'Aria', 'p'),
  ('00000000-0000-0000-0000-0000000000a4', 'Aria', 'p');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid, status) VALUES
  ('00000000-0000-0000-0000-0000000000b3', '00000000-0000-0000-0000-0000000000a3',
   '00000000-0000-0000-0000-0000000000c1', 'active'),
  ('00000000-0000-0000-0000-0000000000b4', '00000000-0000-0000-0000-0000000000a4',
   '00000000-0000-0000-0000-0000000000c1', 'archived');
INSERT INTO engine.world_enrollments (owner_uid, town_enabled) VALUES
  ('00000000-0000-0000-0000-0000000000c1', true), ('00000000-0000-0000-0000-0000000000c2', true);
INSERT INTO engine.world_states (owner_uid, seed, digests, worldview_set_at) VALUES
  ('00000000-0000-0000-0000-0000000000c1', '{}', '{}', now() - interval '1 day'),
  ('00000000-0000-0000-0000-0000000000c2', '{}', '{}', now() - interval '1 day');
)";

std::string post_text(int n) { return "00000000-0000-0000-0000-0000000000f" + std::to_string(n); }
Uuid post_id(int n) { return id(post_text(n)); }

// Post `n` of `...c1`'s `...b1`, or of `...c2`'s `...b2`; `published` is a SQL expression.
std::string post_sql(int n, std::string_view owner, std::string_view published) {
  return "INSERT INTO engine.world_posts (id, owner_uid, instance_id, content, scheduled_at, "
         "published_at) VALUES ('" +
         post_text(n) + "', '" + std::string(owner) + "', '" + std::string(owner == C1 ? B1 : B2) +
         "', 'post " + std::to_string(n) + "', now() - interval '1 hour', " +
         std::string(published) + ");";
}

// Moves a stamp of post `n` to `ago`.
std::string stamp_sql(int n, std::string_view column, std::string_view ago) {
  return "UPDATE engine.world_posts SET " + std::string(column) + " = now() - interval '" +
         std::string(ago) + "' WHERE id = '" + post_text(n) + "';";
}

constexpr std::string_view NO_ERA = "UPDATE engine.world_states SET worldview_set_at = NULL;";

std::vector<Uuid> ids(const std::vector<town::FeedPost>& posts) {
  std::vector<Uuid> out;
  out.reserve(posts.size());
  for (const auto& post : posts) {
    out.push_back(post.post_id);
  }
  return out;
}

asio::awaitable<void> feed(std::string url) {
  std::string sql(TOWN);
  // Three posts of one instant and one before them; one of the other owner.
  sql += post_sql(1, C1, "'2026-12-01T10:00:00Z'");
  sql += post_sql(2, C1, "'2026-12-01T10:00:00Z'");
  sql += post_sql(3, C1, "'2026-12-01T10:00:00Z'");
  sql += post_sql(4, C1, "'2026-12-01T09:00:00Z'");
  sql += post_sql(5, C2, "'2026-12-01T10:00:00Z'");
  // Due, and not due yet.
  sql += post_sql(6, C1, "NULL");
  sql += post_sql(7, C1, "NULL");
  sql += "UPDATE engine.world_posts SET scheduled_at = now() + interval '1 hour' WHERE id = '" +
         post_text(7) + "';";
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::move(sql));
  const Uuid c1 = id(C1);

  // Ties are paged by id, none twice and none left out.
  const auto first = co_await ok(town::feed_page(pool, c1, 2, std::nullopt));
  REQUIRE(ids(first) == std::vector<Uuid>{post_id(3), post_id(2)});
  CHECK(first.front() == town::FeedPost{
                             .post_id = post_id(3),
                             .instance_id = id(B1),
                             .author_name = "Aria",
                             .content = "post 3",
                             .published_at = at("2026-12-01T10:00:00Z"),
                         });
  const auto second = co_await ok(
      town::feed_page(pool, c1, 2, std::pair{first.back().published_at, first.back().post_id}));
  REQUIRE(ids(second) == std::vector<Uuid>{post_id(1), post_id(4)});
  const auto third = co_await ok(
      town::feed_page(pool, c1, 2, std::pair{second.back().published_at, second.back().post_id}));
  CHECK(third.empty());

  // Only a due post of a town that is on is published.
  co_await run_script(pool, "UPDATE engine.world_enrollments SET town_enabled = false");
  const auto off = co_await ok(town::publish_due(pool));
  CHECK(off == 0);
  const auto hidden = co_await ok(town::feed_page(pool, c1, 10, std::nullopt));
  CHECK(hidden.empty());
  const auto unpublished = co_await ok(town::get_post(pool, post_id(6)));
  CHECK(unpublished == std::nullopt);
  co_await run_script(pool, "UPDATE engine.world_enrollments SET town_enabled = true");
  const auto published = co_await ok(town::publish_due(pool));
  CHECK(published == 1);
  const auto due = co_await ok(town::get_post(pool, post_id(6)));
  CHECK(must(due).content == "post 6");

  // A comment round reads the current era alone, and nothing before there is one.
  const auto era = co_await ok(town::round_posts(pool, c1, 10));
  CHECK(ids(era) == std::vector<Uuid>{post_id(6)});
  co_await run_script(pool, std::string(NO_ERA));
  const auto no_era = co_await ok(town::round_posts(pool, c1, 10));
  CHECK(no_era.empty());
  const auto whole = co_await ok(town::feed_page(pool, c1, 10, std::nullopt));
  CHECK(whole.size() == 5);
}

asio::awaitable<void> comments(std::string url) {
  std::string sql(TOWN);
  sql += post_sql(1, C1, "now()");
  sql += post_sql(2, C1, "NULL");
  sql += post_sql(3, C1, "now() - interval '2 days'");
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::move(sql));
  const Uuid c1 = id(C1);

  // The user's comment: on a published post of their own town, whatever its era.
  const auto mine = co_await ok(town::insert_user_comment(pool, c1, post_id(1), "你好"));
  const town::FeedComment comment = must(mine);
  CHECK(comment.post_id == post_id(1));
  CHECK(comment.author_instance_id == std::nullopt);
  CHECK(comment.author_name == std::nullopt);
  CHECK(comment.content == "你好");
  const auto stamped = co_await scalar<std::optional<Timestamp>>(
      pool,
      "SELECT last_user_comment_at FROM engine.world_posts WHERE id = '" + post_text(1) + "'");
  CHECK(stamped == comment.created_at);
  const auto unpublished = co_await ok(town::insert_user_comment(pool, c1, post_id(2), "x"));
  CHECK(unpublished == std::nullopt);
  const auto not_theirs = co_await ok(town::insert_user_comment(pool, id(C2), post_id(1), "x"));
  CHECK(not_theirs == std::nullopt);

  // A round's comment: by another active persona of the owner, on a post of the era.
  const bool written =
      co_await ok(town::insert_round_comment(pool, c1, post_id(1), id(B3), "来啦"));
  CHECK(written);
  const std::vector<std::tuple<std::string_view, int, std::string_view>> refused{
      {C1, 1, B1}, // the post's own author
      {C1, 1, B4}, // archived
      {C1, 1, B2}, // another owner's
      {C2, 1, B3}, // not this owner's post
      {C1, 2, B3}, // not published
      {C1, 3, B3}, // of an earlier era
  };
  for (const auto& [owner, post, author] : refused) {
    const bool dropped =
        co_await ok(town::insert_round_comment(pool, id(owner), post_id(post), id(author), "x"));
    CHECK_FALSE(dropped);
  }

  // A reply: on a post of the era.
  const bool replied = co_await ok(town::insert_reply_comment(pool, post_id(1), id(B1), "谢谢"));
  CHECK(replied);
  const bool old_era = co_await ok(town::insert_reply_comment(pool, post_id(3), id(B1), "x"));
  CHECK_FALSE(old_era);
  const bool no_post = co_await ok(town::insert_reply_comment(pool, post_id(2), id(B1), "x"));
  CHECK_FALSE(no_post);
  const auto today = co_await ok(town::count_replies_today(pool, c1));
  CHECK(today == 1);
  co_await run_script(pool, "UPDATE engine.world_post_comments SET created_at = created_at - "
                            "interval '1 day' WHERE source = 'reply'");
  const auto yesterday = co_await ok(town::count_replies_today(pool, c1));
  CHECK(yesterday == 0);

  // The threads of two posts, in post order, each oldest first.
  const auto other = co_await ok(town::insert_user_comment(pool, c1, post_id(3), "旧"));
  CHECK(other.has_value());
  std::vector<Uuid> both{post_id(3), post_id(1)};
  const auto threads = co_await ok(town::list_comments_for_posts(pool, std::move(both)));
  using Line = std::tuple<Uuid, std::optional<Uuid>, std::optional<std::string>, std::string>;
  std::vector<Line> lines;
  lines.reserve(threads.size());
  for (const auto& c : threads) {
    lines.emplace_back(c.post_id, c.author_instance_id, c.author_name, c.content);
  }
  const std::vector<Line> expected{
      {post_id(1), id(B1), "Aria", "谢谢"},
      {post_id(1), std::nullopt, std::nullopt, "你好"},
      {post_id(1), id(B3), "Aria", "来啦"},
      {post_id(3), std::nullopt, std::nullopt, "旧"},
  };
  CHECK(lines == expected);
  const auto no_posts = co_await ok(town::list_comments_for_posts(pool, std::vector<Uuid>{}));
  CHECK(no_posts.empty());
}

// A comment whose clock is behind the post's stamp leaves the stamp where it is.
asio::awaitable<void> stamps_forward(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool =
      co_await seeded_pool(std::move(url), std::string(TOWN) + post_sql(1, C1, "now()"));
  const auto first = co_await ok(town::insert_user_comment(pool, id(C1), post_id(1), "first"));
  CHECK(first.has_value());
  co_await run_script(
      pool, "UPDATE engine.world_posts SET last_user_comment_at = now() + interval '1 hour'");
  const std::string stamp = "SELECT last_user_comment_at FROM engine.world_posts";
  const auto ahead = co_await scalar<Timestamp>(pool, stamp);
  const auto second = co_await ok(town::insert_user_comment(pool, id(C1), post_id(1), "second"));
  CHECK(second.has_value());
  const auto after = co_await scalar<Timestamp>(pool, stamp);
  CHECK(after == ahead);
}

asio::awaitable<void> rounds(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(
      std::move(url),
      std::string(TOWN) +
          "UPDATE engine.world_enrollments SET town_enabled = false WHERE owner_uid = "
          "'00000000-0000-0000-0000-0000000000c2';");
  const Uuid c1 = id(C1);
  constexpr std::string_view stamp = "SELECT last_comment_round_at FROM engine.world_states WHERE "
                                     "owner_uid = '00000000-0000-0000-0000-0000000000c1'";

  const auto due = co_await ok(town::list_round_candidates(pool, HOUR));
  CHECK(due == std::vector<Uuid>{c1});
  // The first claim has no stamp before it, which is not the same as no claim.
  const auto first = co_await ok(town::claim_comment_round(pool, c1, HOUR));
  REQUIRE(first.has_value());
  CHECK_FALSE(must(first).has_value());
  const auto inside = co_await ok(town::claim_comment_round(pool, c1, HOUR));
  CHECK_FALSE(inside.has_value());
  const auto not_due = co_await ok(town::list_round_candidates(pool, HOUR));
  CHECK(not_due.empty());

  // Past the window two sweepers claim while a third session holds the row, so that each has read
  // the old stamp: one wins, and gets that stamp.
  co_await run_script(pool, "UPDATE engine.world_states SET last_comment_round_at = now() - "
                            "interval '61 minutes'");
  const auto before = co_await scalar<Timestamp>(pool, std::string(stamp));
  auto holder = co_await hold(pool, "SELECT 1 FROM engine.world_states WHERE owner_uid = "
                                    "'00000000-0000-0000-0000-0000000000c1' FOR UPDATE");
  using asio::experimental::awaitable_operators::operator&&;
  const auto [a, b] = co_await (
      town::claim_comment_round(pool, c1, HOUR) &&
      (town::claim_comment_round(pool, c1, HOUR) && commit_once_waited_on(pool, &*holder, 2)));
  REQUIRE(a.has_value());
  REQUIRE(b.has_value());
  CHECK(a->has_value() != b->has_value());
  const auto& won = a->has_value() ? *a : *b;
  CHECK(must(won) == before);
  const auto after = co_await scalar<Timestamp>(pool, std::string(stamp));
  CHECK(after > before);
  // The window counts fractions of a second.
  const auto short_window =
      co_await ok(town::claim_comment_round(pool, c1, std::chrono::duration<double>(1e-6)));
  CHECK(short_window.has_value());

  // Activity: a post published, or the user's comment, after the stamp.
  const Timestamp noon = at("2026-12-01T12:00:00Z");
  const bool quiet = co_await ok(town::has_town_activity_since(pool, c1, std::nullopt));
  CHECK_FALSE(quiet);
  co_await run_script(pool, post_sql(1, C1, "'2026-12-01T12:00:00Z'"));
  const bool ever = co_await ok(town::has_town_activity_since(pool, c1, std::nullopt));
  CHECK(ever);
  const bool since = co_await ok(town::has_town_activity_since(pool, c1, noon));
  CHECK_FALSE(since);
  co_await run_script(pool, "INSERT INTO engine.world_post_comments (post_id, author_instance_id, "
                            "source, content) VALUES ('" +
                                post_text(1) + "', '" + std::string(B3) + "', 'round', 'x')");
  const bool personas_only = co_await ok(town::has_town_activity_since(pool, c1, noon));
  CHECK_FALSE(personas_only);
  const auto comment = co_await ok(town::insert_user_comment(pool, c1, post_id(1), "x"));
  CHECK(comment.has_value());
  const bool commented = co_await ok(town::has_town_activity_since(pool, c1, noon));
  CHECK(commented);
}

asio::awaitable<void> replies(std::string url) {
  std::string sql(TOWN);
  // `...c1`: two posts waiting, the first longer, and one of an earlier era waiting longest.
  // `...c2`: one waiting between them.
  sql += post_sql(1, C1, "now() - interval '2 hours'") +
         stamp_sql(1, "last_user_comment_at", "5 minutes");
  sql += post_sql(2, C1, "now() - interval '2 hours'") +
         stamp_sql(2, "last_user_comment_at", "2 minutes");
  sql += post_sql(3, C1, "now() - interval '3 days'") +
         stamp_sql(3, "last_user_comment_at", "9 minutes");
  sql += post_sql(4, C2, "now() - interval '2 hours'") +
         stamp_sql(4, "last_user_comment_at", "4 minutes");
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::move(sql));
  using Candidates = std::vector<town::ReplyCandidate>;
  const auto candidates = [&pool](std::int64_t limit) {
    return ok(town::list_reply_candidates(pool, HOUR, MINUTE, TEN_MIN, limit));
  };
  const town::ReplyCandidate one{
      .post_id = post_id(1),
      .owner_uid = id(C1),
      .author_instance_id = id(B1),
  };
  const town::ReplyCandidate two{
      .post_id = post_id(2),
      .owner_uid = id(C1),
      .author_instance_id = id(B1),
  };
  const town::ReplyCandidate four{
      .post_id = post_id(4),
      .owner_uid = id(C2),
      .author_instance_id = id(B2),
  };

  const auto all = co_await candidates(10);
  CHECK(all == Candidates{one, four});
  const auto capped = co_await candidates(1);
  CHECK(capped == Candidates{one});

  // Two workers claim a post at once: one wins, and holds it until the cooldown has passed.
  using asio::experimental::awaitable_operators::operator&&;
  const auto [a, b] = co_await (town::claim_reply_cooldown(pool, post_id(1), TEN_MIN) &&
                                town::claim_reply_cooldown(pool, post_id(1), TEN_MIN));
  REQUIRE(a.has_value());
  REQUIRE(b.has_value());
  CHECK(*a != *b);
  const auto cooling = co_await candidates(10);
  CHECK(cooling == Candidates{four, two});
  co_await run_script(pool, stamp_sql(1, "last_reply_at", "11 minutes"));
  const auto cooled = co_await candidates(10);
  CHECK(cooled == Candidates{one, four});
  const bool past = co_await ok(town::claim_reply_cooldown(pool, post_id(1), TEN_MIN));
  CHECK(past);
  const bool gone = co_await ok(town::claim_reply_cooldown(pool, post_id(9), TEN_MIN));
  CHECK_FALSE(gone);

  // Too fresh, too old, answered since, and an archived author.
  co_await run_script(pool, stamp_sql(2, "last_user_comment_at", "30 seconds"));
  const auto fresh = co_await candidates(10);
  CHECK(fresh == Candidates{four});
  co_await run_script(pool, stamp_sql(2, "last_user_comment_at", "61 minutes"));
  const auto old = co_await candidates(10);
  CHECK(old == Candidates{four});
  co_await run_script(pool, stamp_sql(2, "last_user_comment_at", "2 minutes") +
                                "INSERT INTO engine.world_post_comments (post_id, "
                                "author_instance_id, source, content) VALUES ('" +
                                post_text(2) + "', '" + std::string(B3) + "', 'round', 'x');" +
                                "UPDATE engine.persona_instances SET status = 'archived' WHERE "
                                "id = '" +
                                std::string(B2) + "';");
  const auto none = co_await candidates(10);
  CHECK(none.empty());
}

} // namespace

TEST_CASE("repo_world_town::feed_page", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, feed(database.url()));
}

TEST_CASE("repo_world_town::comments", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, comments(database.url()));
}

TEST_CASE("repo_world_town::comment_rounds", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, rounds(database.url()));
}

TEST_CASE("repo_world_town::replies", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, replies(database.url()));
}

TEST_CASE("repo_world_town::user_comment_stamp_never_moves_backwards", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, stamps_forward(database.url()));
}
