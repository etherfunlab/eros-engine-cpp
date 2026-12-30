// SPDX-License-Identifier: MIT
#include "eros/store/repo/world.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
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
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace world = eros::store::repo::world;
using eros::core::NaiveDate;
using eros::core::Timestamp;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::ErrorKind;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::commit_once_waited_on;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::ok;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

constexpr std::chrono::seconds DAY{24 * 3600};
constexpr std::chrono::seconds STALE{1800};
// What the caller binds as the hash of no custom worldview.
constexpr std::string_view NO_WORLDVIEW = "no-worldview";

// The owners of `...b1` and `...b2`, and one nobody knows.
constexpr std::string_view C1 = "00000000-0000-0000-0000-0000000000c1";
constexpr std::string_view C2 = "00000000-0000-0000-0000-0000000000c2";
constexpr std::string_view C9 = "00000000-0000-0000-0000-0000000000c9";
constexpr std::string_view B1 = "00000000-0000-0000-0000-0000000000b1";

// Both owners enrolled, `...c1` with a worldview.
constexpr std::string_view ENROLLED = R"(
INSERT INTO engine.world_enrollments (owner_uid, town_enabled) VALUES
  ('00000000-0000-0000-0000-0000000000c1', true),
  ('00000000-0000-0000-0000-0000000000c2', false);
INSERT INTO engine.world_worldviews (owner_uid, content)
VALUES ('00000000-0000-0000-0000-0000000000c1', '现代都市');
)";

using Claims = std::vector<std::tuple<Uuid, Timestamp>>;

std::vector<float> unit(std::size_t axis) {
  std::vector<float> v(512, 0.0F);
  v.at(axis) = 1.0F;
  return v;
}

// SQL for the same vector.
std::string unit_sql(int axis) {
  return "('[' || repeat('0,', " + std::to_string(axis) + ") || '1' || repeat(',0', " +
         std::to_string(511 - axis) + ") || ']')::vector";
}

std::vector<Uuid> owners(const Claims& claims) {
  std::vector<Uuid> out;
  out.reserve(claims.size());
  for (const auto& claim : claims) {
    out.push_back(std::get<0>(claim));
  }
  std::ranges::sort(out);
  return out;
}

asio::awaitable<Claims> claim(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await ok(world::claim_due(pool, DAY, STALE, 5, std::string(NO_WORLDVIEW)));
}

asio::awaitable<void> claims(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ENROLLED));
  const auto inserted = co_await ok(world::ensure_states_for_enrollments(pool));
  CHECK(inserted == 2);
  const auto again = co_await ok(world::ensure_states_for_enrollments(pool));
  CHECK(again == 0);
  const auto seed = co_await ok(world::load_seed(pool, id(C1)));
  CHECK(must(seed) == Value::object());
  const auto no_seed = co_await ok(world::load_seed(pool, id(C9)));
  CHECK_FALSE(no_seed.has_value());

  // A row another session holds is passed over, not waited for.
  auto holder = co_await ok(pool.acquire());
  co_await ok(eros::store::begin(*holder));
  co_await ok(eros::store::execute_script(*holder,
                                          "SELECT 1 FROM engine.world_states WHERE owner_uid = "
                                          "'00000000-0000-0000-0000-0000000000c1' FOR UPDATE"));
  const auto passed_over = co_await claim(pool);
  CHECK(owners(passed_over) == std::vector<Uuid>{id(C2)});
  co_await ok(eros::store::rollback(*holder));

  // Two sweepers at once share the due owners between them.
  co_await run_script(pool, "UPDATE engine.world_states SET claimed_at = NULL");
  using asio::experimental::awaitable_operators::operator&&;
  auto [first, second] = co_await (claim(pool) && claim(pool));
  first.insert(first.end(), second.begin(), second.end());
  CHECK(owners(first) == std::vector<Uuid>{id(C1), id(C2)});
  const auto none = co_await claim(pool);
  CHECK(none.empty());

  // The token is the stored `claimed_at`; a stale claim is taken over, and the old token then
  // releases and stamps nothing.
  co_await run_script(pool, "UPDATE engine.world_states SET claimed_at = now() - interval '31 "
                            "minutes' WHERE owner_uid = '00000000-0000-0000-0000-0000000000c1'");
  const auto old_token = co_await scalar<Timestamp>(
      pool, "SELECT claimed_at FROM engine.world_states WHERE owner_uid = "
            "'00000000-0000-0000-0000-0000000000c1'");
  const auto taken = co_await claim(pool);
  REQUIRE(taken.size() == 1);
  const auto [owner, token] = taken.front();
  CHECK(owner == id(C1));
  using Stamps = std::tuple<std::optional<Timestamp>, std::optional<Timestamp>>;
  constexpr std::string_view stamps =
      "SELECT last_run_at, claimed_at FROM engine.world_states WHERE owner_uid = "
      "'00000000-0000-0000-0000-0000000000c1'";
  co_await ok(world::release_claim(pool, owner, old_token));
  co_await ok(world::mark_ran(pool, owner, old_token));
  const auto held = co_await row<Stamps>(pool, std::string(stamps));
  CHECK(held == Stamps{std::nullopt, token});

  co_await ok(world::release_claim(pool, owner, token));
  const auto released = co_await claim(pool);
  REQUIRE(owners(released) == std::vector<Uuid>{id(C1)});
  co_await ok(world::mark_ran(pool, owner, std::get<1>(released.front())));
  const auto ran = co_await row<Stamps>(pool, std::string(stamps));
  CHECK(std::get<0>(ran).has_value());
  CHECK(std::get<1>(ran) == std::nullopt);
  const auto rested = co_await claim(pool);
  CHECK(rested.empty());
}

// More owners due than the batch: those never run go first, then the longest since.
asio::awaitable<void> batches(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), R"(
INSERT INTO engine.world_enrollments (owner_uid) VALUES
  ('00000000-0000-0000-0000-0000000000c1'), ('00000000-0000-0000-0000-0000000000c2'),
  ('00000000-0000-0000-0000-0000000000c3'), ('00000000-0000-0000-0000-0000000000c4');
INSERT INTO engine.world_states (owner_uid, seed, digests, last_run_at) VALUES
  ('00000000-0000-0000-0000-0000000000c1', '{}', '{}', now() - interval '2 days'),
  ('00000000-0000-0000-0000-0000000000c2', '{}', '{}', now() - interval '4 days'),
  ('00000000-0000-0000-0000-0000000000c3', '{}', '{}', NULL),
  ('00000000-0000-0000-0000-0000000000c4', '{}', '{}', now() - interval '3 days');
)");
  const std::string no_worldview(NO_WORLDVIEW);
  const auto first = co_await ok(world::claim_due(pool, DAY, STALE, 2, no_worldview));
  CHECK(owners(first) == std::vector<Uuid>{id(C2), id("00000000-0000-0000-0000-0000000000c3")});
  const auto second = co_await ok(world::claim_due(pool, DAY, STALE, 2, no_worldview));
  CHECK(owners(second) == std::vector<Uuid>{id(C1), id("00000000-0000-0000-0000-0000000000c4")});
}

// The state of `...c1` after a round `ago` that stored `hash`, with no claim.
std::string ran_sql(std::string_view ago, std::string_view hash) {
  return "UPDATE engine.world_states SET claimed_at = NULL, last_run_at = now() - interval '" +
         std::string(ago) + "', worldview_hash = '" + std::string(hash) + "';";
}

asio::awaitable<void> dueness(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(
      std::move(url), "INSERT INTO engine.world_enrollments (owner_uid) VALUES "
                      "('00000000-0000-0000-0000-0000000000c1');"
                      "INSERT INTO engine.world_states (owner_uid, seed, digests) VALUES "
                      "('00000000-0000-0000-0000-0000000000c1', '{}', '{}');" +
                          ran_sql("1 hour", NO_WORLDVIEW) +
                          // Never enrolled: never due.
                          "INSERT INTO engine.world_states (owner_uid, seed, digests) VALUES "
                          "('00000000-0000-0000-0000-0000000000c2', '{}', '{}');");
  const std::vector<Uuid> c1{id(C1)};

  const auto rested = co_await claim(pool);
  CHECK(rested.empty());
  co_await run_script(pool, ran_sql("25 hours", NO_WORLDVIEW));
  const auto past_interval = co_await claim(pool);
  CHECK(owners(past_interval) == c1);

  // The row of the worldview the last round read is gone, and there is a persona to run for.
  co_await run_script(pool, ran_sql("1 hour", "a-custom-text"));
  const auto deleted = co_await claim(pool);
  CHECK(owners(deleted) == c1);
  co_await run_script(pool, ran_sql("1 hour", "a-custom-text") +
                                "UPDATE engine.persona_instances SET status = 'archived';");
  const auto no_persona = co_await claim(pool);
  CHECK(no_persona.empty());

  // A worldview written since the last run.
  co_await run_script(pool, "INSERT INTO engine.world_worldviews (owner_uid, content) VALUES "
                            "('00000000-0000-0000-0000-0000000000c1', '古代仙侠')");
  const auto written = co_await claim(pool);
  CHECK(owners(written) == c1);
}

asio::awaitable<void> reads(std::string url) {
  std::string sql(ENROLLED);
  sql += R"(
UPDATE engine.world_enrollments SET stories_enabled = NOT town_enabled;
UPDATE engine.persona_instances SET created_at = '2026-12-02T00:00:00Z';
INSERT INTO engine.persona_genomes (id, name, system_prompt) VALUES
  ('00000000-0000-0000-0000-0000000000a3', 'Aria', 'p'),
  ('00000000-0000-0000-0000-0000000000a4', 'Aria', 'p');
UPDATE engine.persona_genomes SET tip_personality = 'warm', art_metadata = '{"backstory": "bs"}';
INSERT INTO engine.persona_instances (id, genome_id, byoc_key, owner_uid, status, created_at) VALUES
  ('00000000-0000-0000-0000-0000000000b3', '00000000-0000-0000-0000-0000000000a3', NULL,
   '00000000-0000-0000-0000-0000000000c1', 'active', '2026-12-01T00:00:00Z'),
  ('00000000-0000-0000-0000-0000000000b4', '00000000-0000-0000-0000-0000000000a4', NULL,
   '00000000-0000-0000-0000-0000000000c1', 'archived', '2026-12-01T00:00:00Z'),
  ('00000000-0000-0000-0000-0000000000b5', NULL, sha256('k'),
   '00000000-0000-0000-0000-0000000000c1', 'active', '2026-12-01T00:00:00Z');
INSERT INTO engine.companion_memories
  (session_id, user_id, instance_id, content, embedding, category, created_at)
SELECT '00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1',
       v.instance::uuid, v.content, ('[1' || repeat(',0', 511) || ']')::vector, v.category,
       v.at::timestamptz
  FROM (VALUES
    (NULL, 'old', 'fact', '2026-12-01T00:00:00Z'),
    (NULL, '喜欢旅行', 'preference', '2026-12-02T00:00:00Z'),
    (NULL, 'raw', NULL, '2026-12-03T00:00:00Z'),
    ('00000000-0000-0000-0000-0000000000b1', 'line', 'fact', '2026-12-04T00:00:00Z')
  ) v(instance, content, category, at);
)";
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::move(sql));

  const bool c1_town = co_await ok(world::town_enabled(pool, id(C1)));
  const bool c1_stories = co_await ok(world::stories_enabled(pool, id(C1)));
  const bool c2_town = co_await ok(world::town_enabled(pool, id(C2)));
  const bool c2_stories = co_await ok(world::stories_enabled(pool, id(C2)));
  const bool c9_town = co_await ok(world::town_enabled(pool, id(C9)));
  const bool c9_stories = co_await ok(world::stories_enabled(pool, id(C9)));
  CHECK(c1_town);
  CHECK_FALSE(c1_stories);
  CHECK_FALSE(c2_town);
  CHECK(c2_stories);
  CHECK_FALSE(c9_town);
  CHECK_FALSE(c9_stories);

  const auto roster = co_await ok(world::list_active_roster(pool, id(C1), 9));
  REQUIRE(roster.size() == 2);
  CHECK(roster[0].instance_id == id("00000000-0000-0000-0000-0000000000b3"));
  CHECK(roster[0].name == "Aria");
  CHECK(roster[0].tip_personality == "warm");
  CHECK(roster[0].art_metadata["backstory"] == "bs");
  CHECK(roster[1].instance_id == id(B1));
  const auto capped = co_await ok(world::list_active_roster(pool, id(C1), 1));
  CHECK(capped.size() == 1);

  const auto memories = co_await ok(world::recent_extracted_memories(pool, id(C1), 15));
  CHECK(memories == std::vector<std::string>{"喜欢旅行", "old"});
  const auto newest = co_await ok(world::recent_extracted_memories(pool, id(C1), 1));
  CHECK(newest == std::vector<std::string>{"喜欢旅行"});
}

asio::awaitable<void> worldviews(std::string url) {
  std::string sql(ENROLLED);
  sql += "INSERT INTO engine.world_states (owner_uid, seed, digests, worldview_hash) VALUES "
         "('00000000-0000-0000-0000-0000000000c1', '{}', '{}', 'abc'), "
         "('00000000-0000-0000-0000-0000000000c2', '{}', '{}', NULL);";
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::move(sql));

  // The stored content, and what it reads as: ASCII white space is trimmed, a vertical tab and
  // U+3000 are not.
  const std::vector<std::pair<std::string, std::optional<std::string>>> cases{
      {" \t\r\n\f古代 宫廷\n ", "古代 宫廷"},
      {" \t\r\n\f", std::nullopt},
      {"\v", "\v"},
      {"\u3000", "\u3000"},
  };
  for (const auto& [content, custom] : cases) {
    co_await run_script(pool, "UPDATE engine.world_worldviews SET content = '" + content + "'");
    const auto updated_at =
        co_await scalar<Timestamp>(pool, "SELECT updated_at FROM engine.world_worldviews");
    const auto state = co_await ok(world::worldview_state(pool, id(C1)));
    CHECK(state == world::WorldviewState{custom, "abc", updated_at});
  }
  const auto no_row = co_await ok(world::worldview_state(pool, id(C2)));
  CHECK(no_row == world::WorldviewState{});
  const auto no_state = co_await ok(world::worldview_state(pool, id(C9)));
  CHECK(no_state == world::WorldviewState{});
}

// Rows of `...c1` of every kind a new era purges: a fragment of `date`, a published post with the
// user's comment and one still scheduled, and a story row, event and memory.
std::string old_era(std::string_view date) {
  const std::string pair =
      "'00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1'";
  return "INSERT INTO engine.world_memories (owner_uid, instance_id, content, embedding, "
         "script_date) VALUES (" +
         pair + ", 'old fragment', " + unit_sql(1) + ", '" + std::string(date) + "');" +
         "INSERT INTO engine.world_posts (id, owner_uid, instance_id, content, scheduled_at, "
         "published_at) VALUES ('00000000-0000-0000-0000-0000000000f1', " +
         pair + ", 'published', now(), now()), ('00000000-0000-0000-0000-0000000000f2', " + pair +
         ", 'scheduled', now(), NULL);" +
         "INSERT INTO engine.world_post_comments (post_id, content) VALUES "
         "('00000000-0000-0000-0000-0000000000f1', 'hers');" +
         "INSERT INTO engine.persona_story_insights (owner_uid, instance_id) VALUES (" + pair +
         ");" +
         "INSERT INTO engine.persona_story_events (id, owner_uid, instance_id, category, content, "
         "story_date) VALUES ('00000000-0000-0000-0000-0000000000e1', " +
         pair + ", 'work', 'event', current_date);" +
         "INSERT INTO engine.persona_story_memories (event_id, owner_uid, instance_id, content, "
         "embedding, story_date) VALUES ('00000000-0000-0000-0000-0000000000e1', " +
         pair + ", 'memory', " + unit_sql(2) + ", current_date);";
}

// Fragments, posts, comments, story rows, story events and story memories.
using Counts =
    std::tuple<std::int64_t, std::int64_t, std::int64_t, std::int64_t, std::int64_t, std::int64_t>;
constexpr std::string_view COUNTS =
    "SELECT (SELECT count(*) FROM engine.world_memories), (SELECT count(*) FROM "
    "engine.world_posts), (SELECT count(*) FROM engine.world_post_comments), (SELECT count(*) FROM "
    "engine.persona_story_insights), (SELECT count(*) FROM engine.persona_story_events), (SELECT "
    "count(*) FROM engine.persona_story_memories)";

// Version, hash, whether an era was stamped, whether the round ran, whether a claim is held.
using State = std::tuple<std::int32_t, std::optional<std::string>, bool, bool, bool>;
constexpr std::string_view STATE =
    "SELECT seed_version, worldview_hash, worldview_set_at IS NOT NULL, last_run_at IS NOT NULL, "
    "claimed_at IS NOT NULL FROM engine.world_states WHERE owner_uid = "
    "'00000000-0000-0000-0000-0000000000c1'";

world::WorldRound a_round(Timestamp claimed_at, std::optional<Timestamp> worldview_updated_at) {
  world::WorldRound round{
      .seed = Value{{"arc", "new"}},
      .digests = Value{{std::string(B1), "她在准备考试"}},
      .fragments = {},
      .posts = {},
      .script_date = NaiveDate::from_ymd_opt(2026, 12, 25).value_or(NaiveDate{}),
      .retention_days = 30,
      .worldview_hash = "h1",
      .reset = false,
      .worldview_updated_at = worldview_updated_at,
      .claimed_at = claimed_at,
  };
  round.fragments.push_back(
      world::FragmentInsert{.instance_id = id(B1), .content = "first act", .embedding = unit(7)});
  round.posts.push_back(world::PostInsert{
      .instance_id = id(B1),
      .content = "new post",
      .scheduled_at = at("2026-12-25T10:00:00Z"),
  });
  return round;
}

asio::awaitable<Timestamp> token_of_c1(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await scalar<Timestamp>(
      pool, "UPDATE engine.world_states SET claimed_at = clock_timestamp() WHERE owner_uid = "
            "'00000000-0000-0000-0000-0000000000c1' RETURNING claimed_at");
}

asio::awaitable<void> persists(std::string url) {
  std::string sql(ENROLLED);
  sql += old_era("2026-11-25");
  sql += "INSERT INTO engine.world_memories (owner_uid, instance_id, content, embedding, "
         "script_date) VALUES ('00000000-0000-0000-0000-0000000000c1', "
         "'00000000-0000-0000-0000-0000000000b1', 'past retention', " +
         unit_sql(3) + ", '2026-11-24');";
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::move(sql));
  co_await ok(world::ensure_states_for_enrollments(pool));
  const auto seen =
      co_await scalar<Timestamp>(pool, "SELECT updated_at FROM engine.world_worldviews");

  // An ordinary round: the fragment past retention goes, the one on the last day stays.
  const Timestamp first = co_await token_of_c1(pool);
  co_await ok(world::persist_round(pool, id(C1), a_round(first, seen)));
  const auto after_first = co_await row<Counts>(pool, std::string(COUNTS));
  CHECK(after_first == Counts{2, 3, 1, 1, 1, 1});
  const auto state = co_await row<State>(pool, std::string(STATE));
  CHECK(state == State{2, "h1", false, true, false});
  using Post = std::tuple<std::string, Timestamp, std::optional<Timestamp>>;
  const auto post = co_await row<Post>(pool, "SELECT content, scheduled_at, published_at FROM "
                                             "engine.world_posts WHERE content = 'new post'");
  CHECK(post == Post{"new post", at("2026-12-25T10:00:00Z"), std::nullopt});
  const auto seed = co_await ok(world::load_seed(pool, id(C1)));
  CHECK(must(seed) == Value{{"arc", "new"}});
  const auto digest = co_await ok(world::fetch_digest(pool, id(C1), id(B1)));
  CHECK(digest == "她在准备考试");

  // The same round again: its token was released, so nothing is written.
  const auto twice = co_await world::persist_round(pool, id(C1), a_round(first, seen));
  REQUIRE_FALSE(twice.has_value());
  CHECK(twice.error().kind == ErrorKind::RowNotFound);
  const auto after_twice = co_await row<Counts>(pool, std::string(COUNTS));
  CHECK(after_twice == after_first);

  // A lost claim rolls a reset's purge back too.
  const Timestamp lost = co_await token_of_c1(pool);
  const Timestamp second = co_await token_of_c1(pool);
  world::WorldRound late = a_round(lost, seen);
  late.reset = true;
  const auto overtaken = co_await world::persist_round(pool, id(C1), std::move(late));
  REQUIRE_FALSE(overtaken.has_value());
  CHECK(overtaken.error().kind == ErrorKind::RowNotFound);
  const auto after_lost = co_await row<Counts>(pool, std::string(COUNTS));
  CHECK(after_lost == after_first);

  // A reset leaves the published post and its comment, and what the round itself writes.
  world::WorldRound reset = a_round(second, seen);
  reset.reset = true;
  reset.worldview_hash = "h2";
  co_await ok(world::persist_round(pool, id(C1), std::move(reset)));
  const auto after_reset = co_await row<Counts>(pool, std::string(COUNTS));
  CHECK(after_reset == Counts{1, 2, 1, 0, 0, 0});
  const auto new_era = co_await row<State>(pool, std::string(STATE));
  CHECK(new_era == State{3, "h2", true, true, false});
}

asio::awaitable<void> stale_worldviews(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ENROLLED));
  co_await ok(world::ensure_states_for_enrollments(pool));
  const auto seen =
      co_await scalar<Timestamp>(pool, "SELECT updated_at FROM engine.world_worldviews");
  const Timestamp token = co_await token_of_c1(pool);

  // An update that has not committed holds the round, which then finds its worldview changed.
  auto holder = co_await ok(pool.acquire());
  co_await ok(eros::store::begin(*holder));
  co_await ok(eros::store::execute_script(
      *holder, "UPDATE engine.world_worldviews SET content = '科幻星际'"));
  using asio::experimental::awaitable_operators::operator&&;
  const auto changed = co_await (world::persist_round(pool, id(C1), a_round(token, seen)) &&
                                 commit_once_waited_on(pool, &*holder));
  REQUIRE_FALSE(changed.has_value());
  CHECK(changed.error().kind == ErrorKind::RowNotFound);

  // The row is gone, or was written where there was none.
  co_await run_script(pool, "DELETE FROM engine.world_worldviews");
  const auto vanished = co_await world::persist_round(pool, id(C1), a_round(token, seen));
  REQUIRE_FALSE(vanished.has_value());
  CHECK(vanished.error().kind == ErrorKind::RowNotFound);
  co_await run_script(pool, "INSERT INTO engine.world_worldviews (owner_uid, content) VALUES "
                            "('00000000-0000-0000-0000-0000000000c1', 'x')");
  const auto written = co_await world::persist_round(pool, id(C1), a_round(token, std::nullopt));
  REQUIRE_FALSE(written.has_value());
  CHECK(written.error().kind == ErrorKind::RowNotFound);
  const auto untouched = co_await row<State>(pool, std::string(STATE));
  CHECK(untouched == State{1, std::nullopt, false, false, true});
  const auto counts = co_await row<Counts>(pool, std::string(COUNTS));
  CHECK(counts == Counts{0, 0, 0, 0, 0, 0});

  // No row then and none now: the round holds.
  co_await run_script(pool, "DELETE FROM engine.world_worldviews");
  co_await ok(world::persist_round(pool, id(C1), a_round(token, std::nullopt)));
  const auto held = co_await row<State>(pool, std::string(STATE));
  CHECK(held == State{2, "h1", false, true, false});
}

asio::awaitable<void> recalls(std::string url) {
  std::string sql(ENROLLED);
  sql += "INSERT INTO engine.world_states (owner_uid, seed, digests) VALUES "
         "('00000000-0000-0000-0000-0000000000c1', '{}', "
         "'{\"00000000-0000-0000-0000-0000000000b1\": \"busy\", "
         "\"00000000-0000-0000-0000-0000000000b2\": \" \\u3000\"}'), "
         "('00000000-0000-0000-0000-0000000000c9', '{}', "
         "'{\"00000000-0000-0000-0000-0000000000b1\": \"busy\"}');"
         "INSERT INTO engine.world_memories (owner_uid, instance_id, content, embedding, "
         "script_date) VALUES ";
  const std::string c1_b1 =
      "('00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1', ";
  sql += c1_b1 + "'far', " + unit_sql(1) + ", current_date), ";
  sql += c1_b1 + "'near', " + unit_sql(2) + ", current_date), ";
  sql += "('00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b2', "
         "'another persona', " +
         unit_sql(2) + ", current_date), ";
  sql += "('00000000-0000-0000-0000-0000000000c2', '00000000-0000-0000-0000-0000000000b1', "
         "'another owner', " +
         unit_sql(2) + ", current_date);";
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::move(sql));
  const Uuid b1 = id(B1);
  const Uuid b2 = id("00000000-0000-0000-0000-0000000000b2");

  const auto digest = co_await ok(world::fetch_digest(pool, id(C1), b1));
  CHECK(digest == "busy");
  const auto blank = co_await ok(world::fetch_digest(pool, id(C1), b2));
  CHECK(blank == std::nullopt);
  const auto no_entry = co_await ok(world::fetch_digest(pool, id(C1), id(C9)));
  CHECK(no_entry == std::nullopt);
  const auto not_enrolled = co_await ok(world::fetch_digest(pool, id(C9), b1));
  CHECK(not_enrolled == std::nullopt);

  const auto both = co_await ok(world::search_fragments(pool, id(C1), b1, unit(2), 5));
  CHECK(both == std::vector<std::string>{"near", "far"});
  const auto nearest = co_await ok(world::search_fragments(pool, id(C1), b1, unit(2), 1));
  CHECK(nearest == std::vector<std::string>{"near"});
}

} // namespace

TEST_CASE("repo_world::claim_due", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, claims(database.url()));
}

TEST_CASE("repo_world::due_owners", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, dueness(database.url()));
}

TEST_CASE("repo_world::enrollment_roster_and_memories", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, reads(database.url()));
}

TEST_CASE("repo_world::worldview_state", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, worldviews(database.url()));
}

TEST_CASE("repo_world::persist_round", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, persists(database.url()));
}

TEST_CASE("repo_world::persist_round_on_a_stale_worldview", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, stale_worldviews(database.url()));
}

TEST_CASE("repo_world::digest_and_fragments", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, recalls(database.url()));
}

TEST_CASE("repo_world::claim_due_batches", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, batches(database.url()));
}
