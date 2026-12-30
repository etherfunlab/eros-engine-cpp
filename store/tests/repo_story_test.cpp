// SPDX-License-Identifier: MIT
#include "eros/store/repo/story.hpp"

#include "eros/core/events_fwd.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/erasure.hpp"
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
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace erasure = eros::store::repo::erasure;
namespace story = eros::store::repo::story;
using eros::core::EventKind;
using eros::core::NaiveDate;
using eros::core::Timestamp;
using eros::core::Uuid;
using eros::store::ErrorKind;
using eros::store::JsonCodec;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::commit_once_waited_on;
using eros::store::testing::hold;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::ok;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;
using eros::store::testing::wait_for_lock_wait;
using story::StoryInsight;

constexpr std::chrono::seconds EIGHT_HOURS{8 * 3600};
constexpr std::chrono::seconds STALE{1800};
constexpr std::chrono::seconds WINDOW{72 * 3600};

constexpr std::string_view B1 = "00000000-0000-0000-0000-0000000000b1";
constexpr std::string_view B2 = "00000000-0000-0000-0000-0000000000b2";
constexpr std::string_view B3 = "00000000-0000-0000-0000-0000000000b3";
constexpr std::string_view C1 = "00000000-0000-0000-0000-0000000000c1";
constexpr std::string_view C2 = "00000000-0000-0000-0000-0000000000c2";
constexpr std::string_view GONE = "00000000-0000-0000-0000-0000000000ff";

// `...b3`, a second persona of `...c1` made after `...b1`, and its session `...d3`.
constexpr std::string_view SECOND = R"(
INSERT INTO engine.persona_genomes (id, name, system_prompt) VALUES ('00000000-0000-0000-0000-0000000000a3', 'Nova', 'p');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid, created_at)
VALUES ('00000000-0000-0000-0000-0000000000b3', '00000000-0000-0000-0000-0000000000a3', '00000000-0000-0000-0000-0000000000c1', now() + interval '1 minute');
INSERT INTO engine.chat_sessions (id, user_id, instance_id) VALUES ('00000000-0000-0000-0000-0000000000d3', '00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b3');
)";

// The stories of `...c1` are on, those of `...c2` off.
constexpr std::string_view ENROLLED = R"(
INSERT INTO engine.world_enrollments (owner_uid, stories_enabled)
VALUES ('00000000-0000-0000-0000-0000000000c1', true), ('00000000-0000-0000-0000-0000000000c2', false);
)";

using Claims = std::vector<std::tuple<Uuid, Uuid, Timestamp>>;
using Pairs = std::vector<std::tuple<std::string, std::string>>;

std::vector<float> unit(std::size_t axis) {
  std::vector<float> v(512, 0.0F);
  v.at(axis) = 1.0F;
  return v;
}

std::vector<Uuid> instances(const Claims& claims) {
  std::vector<Uuid> out;
  out.reserve(claims.size());
  for (const auto& claim : claims) {
    out.push_back(std::get<0>(claim));
  }
  std::ranges::sort(out);
  return out;
}

std::string json(const StoryInsight& insight) {
  eros::core::json::StructWriter writer;
  JsonCodec<StoryInsight>::write(writer, insight);
  return std::move(writer).text();
}

// The insight `text` holds, or the text of its error.
std::string parsed(std::string_view text) {
  const auto insight = eros::core::json::from_slice(text, &JsonCodec<StoryInsight>::read);
  return insight ? json(*insight) : to_string(insight.error());
}

asio::awaitable<Claims> claim(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await ok(story::claim_due(pool, EIGHT_HOURS, STALE, WINDOW, 8));
}

asio::awaitable<void> insight_rows(std::string url) {
  // `...b4` is archived and `...b5` has no genome; both are older than `...b1`.
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool =
      co_await seeded_pool(std::move(url), std::string(SECOND) + std::string(ENROLLED) + R"(
INSERT INTO engine.persona_genomes (id, name, system_prompt) VALUES ('00000000-0000-0000-0000-0000000000a4', 'Old', 'p');
INSERT INTO engine.persona_instances (id, genome_id, byoc_key, owner_uid, status, created_at) VALUES
  ('00000000-0000-0000-0000-0000000000b4', '00000000-0000-0000-0000-0000000000a4', NULL, '00000000-0000-0000-0000-0000000000c1', 'archived', now() - interval '1 day'),
  ('00000000-0000-0000-0000-0000000000b5', NULL, sha256('k'), '00000000-0000-0000-0000-0000000000c1', 'active', now() - interval '1 day');
UPDATE engine.persona_genomes SET tip_personality = 'warm', art_metadata = '{"backstory": "bs"}'
 WHERE id = '00000000-0000-0000-0000-0000000000a1';
)");
  const auto capped = co_await ok(story::ensure_insight_rows(pool, 1));
  CHECK(capped == 1);
  const auto first =
      co_await scalar<Uuid>(pool, "SELECT instance_id FROM engine.persona_story_insights");
  CHECK(first == id(B1));
  const auto rest = co_await ok(story::ensure_insight_rows(pool, 8));
  CHECK(rest == 1);
  const auto again = co_await ok(story::ensure_insight_rows(pool, 8));
  CHECK(again == 0);

  const auto fresh = co_await ok(story::load_insight_row(pool, id(B1)));
  CHECK(must(fresh) ==
        story::StoryInsightRow{
            .insight = {}, .digest = "", .insight_version = 1, .last_run_at = std::nullopt});
  co_await run_script(pool, R"(
UPDATE engine.persona_story_insights
   SET occupation = '咖啡店店主', interests = ARRAY['手冲咖啡', 'a,"b'], age_min = 25, age_max = -3,
       user_relationship = '刚确认恋爱关系', digest = '正在筹备开店', insight_version = 7,
       last_run_at = '2026-12-01T00:00:00Z'
 WHERE instance_id = '00000000-0000-0000-0000-0000000000b1';
)");
  StoryInsight expected;
  expected.occupation = "咖啡店店主";
  expected.interests = {"手冲咖啡", "a,\"b"};
  expected.age_min = 25;
  expected.age_max = -3;
  expected.user_relationship = "刚确认恋爱关系";
  const auto loaded = co_await ok(story::load_insight_row(pool, id(B1)));
  CHECK(must(loaded) == story::StoryInsightRow{.insight = expected,
                                               .digest = "正在筹备开店",
                                               .insight_version = 7,
                                               .last_run_at = at("2026-12-01T00:00:00Z")});
  const auto gone = co_await ok(story::load_insight_row(pool, id(GONE)));
  CHECK_FALSE(gone.has_value());

  const auto persona = co_await ok(story::instance_persona(pool, id(B1)));
  CHECK(must(persona).name == "Aria");
  CHECK(must(persona).tip_personality == "warm");
  CHECK(must(persona).art_metadata["backstory"] == "bs");
  const auto byoc =
      co_await ok(story::instance_persona(pool, id("00000000-0000-0000-0000-0000000000b5")));
  CHECK_FALSE(byoc.has_value());
}

asio::awaitable<void> claims(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool =
      co_await seeded_pool(std::move(url), std::string(SECOND) + std::string(ENROLLED));
  co_await ok(story::ensure_insight_rows(pool, 8));

  // A row another session holds is passed over, not waited for.
  auto holder = co_await ok(pool.acquire());
  co_await ok(eros::store::begin(*holder));
  co_await ok(eros::store::execute_script(
      *holder, "SELECT 1 FROM engine.persona_story_insights WHERE instance_id = "
               "'00000000-0000-0000-0000-0000000000b1' FOR UPDATE"));
  const auto passed_over = co_await claim(pool);
  REQUIRE(passed_over.size() == 1);
  CHECK(std::get<0>(passed_over.front()) == id(B3));
  CHECK(std::get<1>(passed_over.front()) == id(C1));
  co_await ok(eros::store::rollback(*holder));

  // Two sweepers at once share the due personas between them.
  co_await run_script(pool, "UPDATE engine.persona_story_insights SET claimed_at = NULL");
  using asio::experimental::awaitable_operators::operator&&;
  auto [first, second] = co_await (claim(pool) && claim(pool));
  first.insert(first.end(), second.begin(), second.end());
  CHECK(instances(first) == std::vector<Uuid>{id(B1), id(B3)});
  const auto none = co_await claim(pool);
  CHECK(none.empty());

  // A stale claim is taken over, and the old token then releases and stamps nothing.
  co_await run_script(pool,
                      "UPDATE engine.persona_story_insights SET claimed_at = now() - interval '31 "
                      "minutes' WHERE instance_id = '00000000-0000-0000-0000-0000000000b1'");
  const auto old_token =
      co_await scalar<Timestamp>(pool, "SELECT claimed_at FROM engine.persona_story_insights WHERE "
                                       "instance_id = '00000000-0000-0000-0000-0000000000b1'");
  const auto taken = co_await claim(pool);
  REQUIRE(instances(taken) == std::vector<Uuid>{id(B1)});
  const Timestamp token = std::get<2>(taken.front());
  using Stamps = std::tuple<std::optional<Timestamp>, std::optional<Timestamp>>;
  const std::string stamps = "SELECT last_run_at, claimed_at FROM engine.persona_story_insights "
                             "WHERE instance_id = '00000000-0000-0000-0000-0000000000b1'";
  co_await ok(story::release_claim(pool, id(B1), old_token));
  co_await ok(story::mark_ran(pool, id(B1), old_token));
  const auto held = co_await row<Stamps>(pool, stamps);
  CHECK(held == Stamps{std::nullopt, token});

  co_await ok(story::release_claim(pool, id(B1), token));
  const auto released = co_await claim(pool);
  REQUIRE(instances(released) == std::vector<Uuid>{id(B1)});
  co_await ok(story::mark_ran(pool, id(B1), std::get<2>(released.front())));
  const auto ran = co_await row<Stamps>(pool, stamps);
  CHECK(std::get<0>(ran).has_value());
  CHECK(std::get<1>(ran) == std::nullopt);
  const auto rested = co_await claim(pool);
  CHECK(rested.empty());
  co_await run_script(pool,
                      "UPDATE engine.persona_story_insights SET last_run_at = now() - interval '9 "
                      "hours' WHERE instance_id = '00000000-0000-0000-0000-0000000000b1'");
  const auto due_again = co_await claim(pool);
  CHECK(instances(due_again) == std::vector<Uuid>{id(B1)});
}

// More personas due than the batch: those never run go first, then the longest since.
asio::awaitable<void> batches(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool =
      co_await seeded_pool(std::move(url), std::string(SECOND) + std::string(ENROLLED) + R"(
INSERT INTO engine.persona_genomes (id, name, system_prompt) VALUES
  ('00000000-0000-0000-0000-0000000000a4', 'Lyra', 'p'), ('00000000-0000-0000-0000-0000000000a5', 'Mira', 'p');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid) VALUES
  ('00000000-0000-0000-0000-0000000000b4', '00000000-0000-0000-0000-0000000000a4', '00000000-0000-0000-0000-0000000000c1'),
  ('00000000-0000-0000-0000-0000000000b5', '00000000-0000-0000-0000-0000000000a5', '00000000-0000-0000-0000-0000000000c1');
INSERT INTO engine.chat_sessions (user_id, instance_id) VALUES
  ('00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b4'),
  ('00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b5');
INSERT INTO engine.persona_story_insights (instance_id, owner_uid, last_run_at) VALUES
  ('00000000-0000-0000-0000-0000000000b1', '00000000-0000-0000-0000-0000000000c1', now() - interval '2 days'),
  ('00000000-0000-0000-0000-0000000000b3', '00000000-0000-0000-0000-0000000000c1', NULL),
  ('00000000-0000-0000-0000-0000000000b4', '00000000-0000-0000-0000-0000000000c1', now() - interval '4 days'),
  ('00000000-0000-0000-0000-0000000000b5', '00000000-0000-0000-0000-0000000000c1', now() - interval '3 days');
)");
  const auto first = co_await ok(story::claim_due(pool, EIGHT_HOURS, STALE, WINDOW, 2));
  CHECK(instances(first) == std::vector<Uuid>{id(B3), id("00000000-0000-0000-0000-0000000000b4")});
  const auto second = co_await ok(story::claim_due(pool, EIGHT_HOURS, STALE, WINDOW, 2));
  CHECK(instances(second) == std::vector<Uuid>{id(B1), id("00000000-0000-0000-0000-0000000000b5")});
}

asio::awaitable<void> dueness(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ENROLLED));
  co_await ok(story::ensure_insight_rows(pool, 8));
  // Each change alone keeps the persona from being due; the next one undoes it.
  const std::vector<std::pair<std::string_view, std::string_view>> changes{
      {
          "UPDATE engine.chat_sessions SET last_active_at = now() - interval '100 hours'",
          "UPDATE engine.chat_sessions SET last_active_at = now() - interval '1 hour'",
      },
      {
          "UPDATE engine.chat_sessions SET archived = true",
          "UPDATE engine.chat_sessions SET archived = false",
      },
      {
          "UPDATE engine.persona_instances SET status = 'archived'",
          "UPDATE engine.persona_instances SET status = 'active'",
      },
      {
          "UPDATE engine.world_enrollments SET stories_enabled = false",
          "UPDATE engine.world_enrollments SET stories_enabled = true",
      },
  };
  for (const auto& [change, undo] : changes) {
    INFO(change);
    co_await run_script(pool, std::string(change));
    const auto not_due = co_await claim(pool);
    CHECK(not_due.empty());
    co_await run_script(pool, std::string(undo));
  }
  // No worldview is needed.
  const auto due = co_await claim(pool);
  CHECK(instances(due) == std::vector<Uuid>{id(B1)});
}

asio::awaitable<void> story_events(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(SECOND) + R"(
INSERT INTO engine.persona_story_events
  (owner_uid, instance_id, category, content, story_date, created_at) VALUES
  ('00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1', 'life', 'old', '2026-12-01', '2026-12-01T00:00:00Z'),
  ('00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1', 'work', 'e1', '2026-12-10', '2026-12-10T10:00:00Z'),
  ('00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1', 'life', 'e2', '2026-12-10', '2026-12-10T11:00:00Z'),
  ('00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b3', 'life', 'n1', '2026-12-10', '2026-12-10T12:00:00Z'),
  ('00000000-0000-0000-0000-0000000000c2', '00000000-0000-0000-0000-0000000000b2', 'life', 'other', '2026-12-10', '2026-12-10T12:00:00Z');
)");
  const auto recent = co_await ok(story::recent_events(pool, id(B1), 2));
  CHECK(recent == Pairs{{"work", "e1"}, {"life", "e2"}});

  // The bound itself is outside.
  const auto since = co_await ok(story::events_since(pool, id(C1), at("2026-12-01T00:00:00Z"), 5));
  REQUIRE(since.size() == 2);
  CHECK(since.at(id(B1)) == Pairs{{"work", "e1"}, {"life", "e2"}});
  CHECK(since.at(id(B3)) == Pairs{{"life", "n1"}});
  const auto capped = co_await ok(story::events_since(pool, id(C1), at("2026-11-01T00:00:00Z"), 1));
  CHECK(capped.at(id(B1)) == Pairs{{"life", "e2"}});
}

asio::awaitable<void> evidence(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(SECOND) + R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel, archived) VALUES
  ('00000000-0000-0000-0000-0000000000d4', '00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1', 'text', false),
  ('00000000-0000-0000-0000-0000000000d5', '00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1', 'activity', false),
  ('00000000-0000-0000-0000-0000000000d6', '00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1', 'text', true);
INSERT INTO engine.chat_messages
  (session_id, role, content, channel, truncated, assistant_action_type, sent_at)
SELECT v.session_id::uuid, v.role, v.content, v.channel, v.truncated, v.action,
       now() - make_interval(mins => v.mins)
  FROM (VALUES
    ('00000000-0000-0000-0000-0000000000d1', 'user', 'too old', NULL, false, NULL, 11521),
    ('00000000-0000-0000-0000-0000000000d1', 'assistant', 'too old', NULL, false, NULL, 11520),
    ('00000000-0000-0000-0000-0000000000d1', 'assistant', 'no question', NULL, false, NULL, 100),
    ('00000000-0000-0000-0000-0000000000d1', 'user', 'replaced', NULL, false, NULL, 95),
    ('00000000-0000-0000-0000-0000000000d1', 'user', 'q1', NULL, false, NULL, 90),
    ('00000000-0000-0000-0000-0000000000d1', 'user', 'voice', 'voice', false, NULL, 89),
    ('00000000-0000-0000-0000-0000000000d1', 'assistant', 'cut', NULL, true, NULL, 88),
    ('00000000-0000-0000-0000-0000000000d1', 'assistant', 'on her own', NULL, false, 'proactive', 87),
    ('00000000-0000-0000-0000-0000000000d4', 'user', 'q2', NULL, false, NULL, 86),
    ('00000000-0000-0000-0000-0000000000d1', 'assistant', 'a1', NULL, false, 'reply', 85),
    ('00000000-0000-0000-0000-0000000000d1', 'assistant', 'second reply', NULL, false, 'reply', 84),
    ('00000000-0000-0000-0000-0000000000d4', 'assistant', 'a2', NULL, false, 'reply', 80),
    ('00000000-0000-0000-0000-0000000000d3', 'user', 'other persona', NULL, false, NULL, 70),
    ('00000000-0000-0000-0000-0000000000d3', 'assistant', 'other persona', NULL, false, NULL, 69),
    ('00000000-0000-0000-0000-0000000000d5', 'user', 'date', NULL, false, NULL, 68),
    ('00000000-0000-0000-0000-0000000000d5', 'assistant', 'date', NULL, false, NULL, 67),
    ('00000000-0000-0000-0000-0000000000d6', 'user', 'archived', NULL, false, NULL, 66),
    ('00000000-0000-0000-0000-0000000000d6', 'assistant', 'archived', NULL, false, NULL, 65),
    ('00000000-0000-0000-0000-0000000000d1', 'user', 'unanswered', NULL, false, NULL, 10)
  ) v(session_id, role, content, channel, truncated, action, mins);
)");
  const auto pairs = co_await ok(story::chat_evidence(pool, id(C1), id(B1), 7, 60));
  CHECK(pairs == Pairs{{"q1", "a1"}, {"q2", "a2"}});
  // A `cap_turns` of one reads the four newest rows alone, which here hold no question with its
  // reply.
  const auto newest = co_await ok(story::chat_evidence(pool, id(C1), id(B1), 7, 1));
  CHECK(newest == Pairs{});
  co_await run_script(
      pool, "DELETE FROM engine.chat_messages WHERE content IN ('unanswered', 'second reply')");
  const auto capped = co_await ok(story::chat_evidence(pool, id(C1), id(B1), 7, 1));
  CHECK(capped == Pairs{{"q2", "a2"}});
  const auto stranger = co_await ok(story::chat_evidence(pool, id(C2), id(B1), 7, 60));
  CHECK(stranger.empty());
}

constexpr std::string_view NOW = "2026-12-20T12:00:00Z";
constexpr std::string_view WEEK_AGO = "2026-12-13T12:00:00Z";

using Told = std::vector<std::tuple<EventKind, std::optional<std::string>>>;

Told told(const std::vector<story::StoryLifeEvent>& events) {
  Told out;
  out.reserve(events.size());
  for (const auto& event : events) {
    out.emplace_back(event.event.kind, event.told);
  }
  return out;
}

asio::awaitable<void> events_window(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), R"(
INSERT INTO engine.persona_events (instance_id, session_id, event_key, kind, started_at, ends_at)
SELECT v.instance_id::uuid, '00000000-0000-0000-0000-0000000000d1', v.key, v.kind, v.started_at::timestamptz, v.ends_at::timestamptz
  FROM (VALUES
    ('00000000-0000-0000-0000-0000000000b1', 'k1', 'long_trip', '2026-12-12T12:00:00Z', '2026-12-20T13:00:00Z'),
    ('00000000-0000-0000-0000-0000000000b1', 'k2', 'reading', '2026-12-11T12:00:00Z', '2026-12-11T14:00:00Z'),
    ('00000000-0000-0000-0000-0000000000b1', 'k3', 'gaming', '2026-12-17T12:00:00Z', '2026-12-17T13:00:00Z'),
    ('00000000-0000-0000-0000-0000000000b1', 'k4', 'asleep', '2026-12-18T12:00:00Z', '2026-12-18T13:00:00Z'),
    ('00000000-0000-0000-0000-0000000000b1', 'k5', 'want_quarrel', '2026-12-19T12:00:00Z', '2026-12-19T13:00:00Z'),
    ('00000000-0000-0000-0000-0000000000b1', 'k6', 'gaming', '2026-12-20T12:00:01Z', '2026-12-20T13:00:00Z'),
    ('00000000-0000-0000-0000-0000000000b2', 'k7', 'gaming', '2026-12-19T12:00:00Z', '2026-12-19T13:00:00Z')
  ) v(instance_id, key, kind, started_at, ends_at);
)");
  const auto capped = co_await ok(story::life_events(pool, id(B1), at(WEEK_AGO), at(NOW), 2));
  CHECK(told(capped) == Told{{EventKind::WantQuarrel, std::nullopt},
                             {EventKind::Asleep, std::nullopt},
                             {EventKind::LongTrip, std::nullopt}});
  REQUIRE_FALSE(capped.empty());
  CHECK(capped.front().event.session_id == id("00000000-0000-0000-0000-0000000000d1"));
  CHECK(capped.front().event.started_at == at("2026-12-19T12:00:00Z"));
  CHECK(capped.front().event.ends_at == at("2026-12-19T13:00:00Z"));
  const auto all = co_await ok(story::life_events(pool, id(B1), at(WEEK_AGO), at(NOW), 30));
  CHECK(all.size() == 4);
}

asio::awaitable<void> events_told(std::string url) {
  // `...d6` is archived. `...e4` is deleted after its event is placed.
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, archived)
VALUES ('00000000-0000-0000-0000-0000000000d6', '00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1', true);
INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES
  ('00000000-0000-0000-0000-0000000000e1', '00000000-0000-0000-0000-0000000000d1', 'assistant', '我遇到一只猫'),
  ('00000000-0000-0000-0000-0000000000e3', '00000000-0000-0000-0000-0000000000d6', 'assistant', '前任找我了'),
  ('00000000-0000-0000-0000-0000000000e4', '00000000-0000-0000-0000-0000000000d1', 'assistant', '烦死了'),
  ('00000000-0000-0000-0000-0000000000e8', '00000000-0000-0000-0000-0000000000d1', 'user', '我们一起去吧'),
  ('00000000-0000-0000-0000-0000000000e9', '00000000-0000-0000-0000-0000000000d1', 'user', '一起散步');
INSERT INTO engine.persona_events
  (instance_id, session_id, event_key, kind, started_at, ends_at, message_id)
SELECT '00000000-0000-0000-0000-0000000000b1', v.session_id::uuid, v.kind, v.kind, '2026-12-20T12:00:00Z'::timestamptz - make_interval(hours => v.ago),
       '2026-12-20T13:00:00Z'::timestamptz - make_interval(hours => v.ago), v.message_id::uuid
  FROM (VALUES
    ('00000000-0000-0000-0000-0000000000d1', 'animal_encounter', 10, '00000000-0000-0000-0000-0000000000e1'),
    ('00000000-0000-0000-0000-0000000000d1', 'asleep', 20, NULL),
    ('00000000-0000-0000-0000-0000000000d6', 'ex_message', 30, '00000000-0000-0000-0000-0000000000e3'),
    ('00000000-0000-0000-0000-0000000000d1', 'irritable', 40, '00000000-0000-0000-0000-0000000000e4'),
    ('00000000-0000-0000-0000-0000000000d6', 'taking_space', 50, NULL),
    (NULL, 'fell_out', 60, NULL),
    ('00000000-0000-0000-0000-0000000000d1', 'bogus_kind', 70, NULL),
    ('00000000-0000-0000-0000-0000000000d1', 'swimming_together', 80, '00000000-0000-0000-0000-0000000000e8'),
    ('00000000-0000-0000-0000-0000000000d1', 'walking_together', 90, '00000000-0000-0000-0000-0000000000e9'),
    ('00000000-0000-0000-0000-0000000000d1', 'taking_space', 100, NULL)
  ) v(session_id, kind, ago, message_id);
DELETE FROM engine.chat_messages WHERE id = '00000000-0000-0000-0000-0000000000e4';
)");
  const auto events = co_await ok(story::life_events(pool, id(B1), at(WEEK_AGO), at(NOW), 30));
  CHECK(told(events) == Told{{EventKind::AnimalEncounter, "我遇到一只猫"},
                             {EventKind::Asleep, std::nullopt},
                             {EventKind::ExMessage, std::nullopt},
                             {EventKind::Irritable, std::nullopt},
                             {EventKind::SwimmingTogether, std::nullopt},
                             {EventKind::WalkingTogether, std::nullopt},
                             {EventKind::TakingSpace, std::nullopt}});
  REQUIRE(events.size() == 7);
  CHECK(events[4].event.message_id == id("00000000-0000-0000-0000-0000000000e8"));
}

asio::awaitable<void> events_kept_out(std::string url) {
  // Every kind once, long over, then every kind once under way.
  std::string sql = "INSERT INTO engine.persona_events (instance_id, session_id, event_key, kind, "
                    "started_at, ends_at) VALUES ";
  std::vector<EventKind> kinds(eros::core::EventKind_ALL.begin(), eros::core::EventKind_ALL.end());
  kinds.insert(kinds.end(), eros::core::EventKind_SPECIAL.begin(),
               eros::core::EventKind_SPECIAL.end());
  for (const EventKind kind : kinds) {
    sql += std::format(
        "('00000000-0000-0000-0000-0000000000b1', '00000000-0000-0000-0000-0000000000d1', "
        "'over-{0}', '{0}', '2026-12-19T00:00:00Z', '2026-12-19T01:00:00Z'),"
        "('00000000-0000-0000-0000-0000000000b2', '00000000-0000-0000-0000-0000000000d1', "
        "'now-{0}', '{0}', '2026-12-20T11:00:00Z', '2026-12-20T13:00:00Z'),",
        eros::core::as_str(kind));
  }
  sql.back() = ';';
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::move(sql));

  // What the story of `instance` leaves out, sorted by name.
  const auto missing = [&kinds](const std::vector<story::StoryLifeEvent>& events) {
    std::vector<std::string> out;
    for (const EventKind kind : kinds) {
      if (std::ranges::none_of(events, [&](const auto& e) { return e.event.kind == kind; })) {
        out.emplace_back(eros::core::as_str(kind));
      }
    }
    std::ranges::sort(out);
    return out;
  };
  const std::vector<std::string> together{
      "asleep_together",           "bathing_together",         "custom_together",
      "free_diving_together",      "having_sex_together",      "naked_catching_fish_together",
      "naked_dancing_together",    "naked_hiking_together",    "naked_horse_riding_together",
      "naked_hot_spring_together", "naked_massaging_together", "naked_skiing_together",
      "naked_surfing_together",    "naked_yoga_together",      "on_a_date",
      "showering_together",        "skinny_dipping_together",  "streaking_together",
      "using_toilet_together",
  };
  const auto over = co_await ok(story::life_events(pool, id(B1), at(WEEK_AGO), at(NOW), 1000));
  CHECK(missing(over) == together);

  // Under way, a false alarm is left out as well.
  std::vector<std::string> with_scares = together;
  for (const EventKind kind : kinds) {
    if (eros::core::is_false_alarm(kind)) {
      with_scares.emplace_back(eros::core::as_str(kind));
    }
  }
  std::ranges::sort(with_scares);
  CHECK(with_scares.size() > together.size());
  const auto under_way = co_await ok(story::life_events(pool, id(B2), at(WEEK_AGO), at(NOW), 0));
  CHECK(missing(under_way) == with_scares);
}

asio::awaitable<void> choices(std::string url) {
  // `...d6` is archived. `...e2` is deleted after it is asked.
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(SECOND) + R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, archived)
VALUES ('00000000-0000-0000-0000-0000000000d6', '00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1', true);
INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES
  ('00000000-0000-0000-0000-0000000000e1', '00000000-0000-0000-0000-0000000000d1', 'assistant', '我们先分开一阵子好吗'), ('00000000-0000-0000-0000-0000000000e2', '00000000-0000-0000-0000-0000000000d1', 'assistant', '我想静一静');
INSERT INTO engine.persona_events (id, instance_id, session_id, event_key, kind, started_at, ends_at)
VALUES ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000b1', '00000000-0000-0000-0000-0000000000d1', 'k1', 'taking_space', '2026-12-19T13:00:00Z', '2026-12-20T00:40:00Z');
INSERT INTO engine.life_choices
  (id, session_id, kind, status, tier_gap, asked_at, resolved_at, message_id, event_id)
SELECT v.id::uuid, v.session_id::uuid, v.kind, v.status,
       CASE WHEN v.kind = 'ask_for_space' THEN 2 END, v.asked_at::timestamptz,
       v.resolved_at::timestamptz, v.message_id::uuid, v.event_id::uuid
  FROM (VALUES
    ('00000000-0000-0000-0000-000000000001', '00000000-0000-0000-0000-0000000000d1', 'ask_for_space', 'accepted', '2026-12-19T12:00:00Z', '2026-12-19T13:00:00Z', '00000000-0000-0000-0000-0000000000e1', '00000000-0000-0000-0000-0000000000f1'),
    ('00000000-0000-0000-0000-000000000002', '00000000-0000-0000-0000-0000000000d1', 'confess', 'declined', '2026-12-18T12:00:00Z', '2026-12-18T13:00:00Z', '00000000-0000-0000-0000-0000000000e2', NULL),
    ('00000000-0000-0000-0000-000000000003', '00000000-0000-0000-0000-0000000000d1', 'partner_up', 'ignored', '2026-12-17T12:00:00Z', NULL, NULL, NULL),
    ('00000000-0000-0000-0000-000000000004', '00000000-0000-0000-0000-0000000000d1', 'propose', 'pending', '2026-12-16T12:00:00Z', NULL, NULL, NULL),
    ('00000000-0000-0000-0000-000000000005', '00000000-0000-0000-0000-0000000000d1', 'break_up', 'pending', '2026-12-13T12:00:00Z', NULL, NULL, NULL),
    ('00000000-0000-0000-0000-000000000006', '00000000-0000-0000-0000-0000000000d1', 'break_up', 'pending', '2026-12-13T11:59:59Z', NULL, NULL, NULL),
    ('00000000-0000-0000-0000-000000000007', '00000000-0000-0000-0000-0000000000d1', 'sleep_together', 'declined', '2026-12-19T12:00:00Z', NULL, NULL, NULL),
    ('00000000-0000-0000-0000-000000000008', '00000000-0000-0000-0000-0000000000d1', 'fall_asleep_together', 'declined', '2026-12-19T12:00:00Z', NULL, NULL, NULL),
    ('00000000-0000-0000-0000-000000000009', '00000000-0000-0000-0000-0000000000d6', 'propose', 'pending', '2026-12-19T12:00:00Z', NULL, NULL, NULL),
    ('00000000-0000-0000-0000-00000000000a', '00000000-0000-0000-0000-0000000000d3', 'propose', 'pending', '2026-12-19T12:00:00Z', NULL, NULL, NULL)
  ) v(id, session_id, kind, status, asked_at, resolved_at, message_id, event_id);
DELETE FROM engine.chat_messages WHERE id = '00000000-0000-0000-0000-0000000000e2';
)");
  const auto all = co_await ok(story::life_choices(pool, id(C1), id(B1), at(WEEK_AGO), 10));
  std::vector<std::string> kinds;
  kinds.reserve(all.size());
  for (const auto& choice : all) {
    kinds.push_back(choice.choice.kind);
  }
  REQUIRE(kinds == std::vector<std::string>{"ask_for_space", "confess", "partner_up", "propose",
                                            "break_up"});
  CHECK(all[0] ==
        story::StoryLifeChoice{.choice = {.id = id("00000000-0000-0000-0000-000000000001"),
                                          .session_id = id("00000000-0000-0000-0000-0000000000d1"),
                                          .kind = "ask_for_space",
                                          .status = "accepted",
                                          .tier_gap = 2,
                                          .asked_at = at("2026-12-19T12:00:00Z"),
                                          .resolved_at = at("2026-12-19T13:00:00Z"),
                                          .message_id = id("00000000-0000-0000-0000-0000000000e1"),
                                          .event_id = id("00000000-0000-0000-0000-0000000000f1")},
                               .asked = "我们先分开一阵子好吗",
                               .separation_hours = 12});
  CHECK(all[1].choice.status == "declined");
  CHECK_FALSE(all[1].choice.tier_gap.has_value());
  CHECK_FALSE(all[1].asked.has_value());
  CHECK_FALSE(all[1].separation_hours.has_value());
  const auto capped = co_await ok(story::life_choices(pool, id(C1), id(B1), at(WEEK_AGO), 1));
  CHECK(capped.size() == 1);
}

asio::awaitable<void> snapshot(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), R"(
UPDATE engine.chat_sessions SET last_active_at = now() - interval '10 days' WHERE id = '00000000-0000-0000-0000-0000000000d1';
UPDATE engine.chat_sessions SET last_active_at = now() - interval '1 hour' WHERE id = '00000000-0000-0000-0000-0000000000d2';
)");
  const auto none = co_await ok(story::affinity_snapshot(pool, id(C1), id(B1)));
  CHECK_FALSE(none.has_value());
  co_await run_script(pool, R"(
INSERT INTO engine.companion_affinity
  (session_id, user_id, instance_id, warmth, trust, intrigue, intimacy, patience, tension,
   relationship_status, cold_war_since) VALUES
  ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1', 0.5, 0.25, 0.5, 0.125, 0.75, 0.375, 'dating', now()),
  ('00000000-0000-0000-0000-0000000000d2', '00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1', 0.5, 0.75, 0.25, 0.125, 0.75, 0.375, 'none', NULL);
)");
  const auto latest = co_await ok(story::affinity_snapshot(pool, id(C1), id(B1)));
  CHECK(must(latest) == story::StoryAffinity{.warmth = 0.5,
                                             .trust = 0.75,
                                             .intrigue = 0.25,
                                             .intimacy = 0.125,
                                             .patience = 0.75,
                                             .tension = 0.375,
                                             .bond = 0.5,
                                             .chemistry = 0.25,
                                             .relationship_status = "none",
                                             .cold_war = false});
  co_await run_script(pool, "UPDATE engine.chat_sessions SET archived = true WHERE id = "
                            "'00000000-0000-0000-0000-0000000000d2'");
  const auto other = co_await ok(story::affinity_snapshot(pool, id(C1), id(B1)));
  CHECK(must(other).relationship_status == "dating");
  CHECK(must(other).cold_war);
}

asio::awaitable<void> persists(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ENROLLED) + R"(
INSERT INTO engine.persona_story_events (id, owner_uid, instance_id, category, content, story_date)
VALUES ('00000000-0000-0000-0000-0000000000e1', '00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1', 'life', 'past', '2026-11-19'),
       ('00000000-0000-0000-0000-0000000000e2', '00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1', 'life', 'kept', '2026-11-20'),
       ('00000000-0000-0000-0000-0000000000e3', '00000000-0000-0000-0000-0000000000c2', '00000000-0000-0000-0000-0000000000b2', 'life', 'other', '2026-01-01');
INSERT INTO engine.persona_story_memories
  (owner_uid, instance_id, event_id, content, embedding, story_date)
SELECT owner_uid, instance_id, id, content, ('[1' || repeat(',0', 511) || ']')::vector, story_date
  FROM engine.persona_story_events;
)");
  co_await ok(story::ensure_insight_rows(pool, 8));
  const auto due = co_await claim(pool);
  REQUIRE(due.size() == 1);

  StoryInsight insight;
  insight.city = "city";
  insight.location = "location";
  insight.hometown = "hometown";
  insight.nationality = "nationality";
  insight.occupation = "occupation";
  insight.mbti_guess = "mbti_guess";
  insight.love_values = "love_values";
  insight.emotional_needs = "emotional_needs";
  insight.life_rhythm = "life_rhythm";
  insight.education = "education";
  insight.family = "family";
  insight.relationship_history = "relationship_history";
  insight.social_pattern = "social_pattern";
  insight.future_plans = "future_plans";
  insight.finance_status = "finance_status";
  insight.interests = {"interests 1", "interests 2"};
  insight.personality_traits = {"personality_traits 1", "personality_traits 2"};
  insight.preferred_gender = "preferred_gender";
  insight.age_min = 19;
  insight.age_max = 20;
  insight.deal_breakers = {"deal_breakers 1", "deal_breakers 2"};
  insight.work_history = "work_history";
  insight.romance_history = "romance_history";
  insight.family_of_origin = "family_of_origin";
  insight.user_relationship = "user_relationship";
  const story::StoryRound round{
      .insight = insight,
      .digest = "开店进入倒计时",
      .events =
          {
              {.category = "work", .content = "e1", .embedding = unit(7)},
              {.category = "life", .content = "e2", .embedding = unit(8)},
          },
      .story_date = NaiveDate::from_ymd_opt(2026, 12, 20).value_or(NaiveDate{}),
      .retention_days = 30,
      .claimed_at = std::get<2>(due.front()),
  };
  co_await ok(story::persist_round(pool, id(B1), id(C1), round));

  const auto stored = co_await ok(story::load_insight_row(pool, id(B1)));
  CHECK(must(stored).insight == insight);
  CHECK(must(stored).digest == "开店进入倒计时");
  CHECK(must(stored).insight_version == 2);
  CHECK(must(stored).last_run_at.has_value());
  const std::string unclaimed =
      "SELECT count(*) FROM engine.persona_story_insights WHERE claimed_at IS NULL";
  const auto released = co_await scalar<std::int64_t>(pool, unclaimed);
  CHECK(released == 1);
  // An event or memory of the last day kept stays, and each new event has its memory.
  const std::string log =
      "SELECT (SELECT string_agg(content, ',' ORDER BY content) FROM engine.persona_story_events),"
      "(SELECT string_agg(m.content, ',' ORDER BY m.content) FROM engine.persona_story_memories m "
      "JOIN engine.persona_story_events e ON e.id = m.event_id AND e.content = m.content AND "
      "e.story_date = m.story_date)";
  using Log = std::tuple<std::string, std::string>;
  const auto first = co_await row<Log>(pool, log);
  CHECK(first == Log{"e1,e2,kept,other", "e1,e2,kept,other"});

  // The same round again: its claim is spent, and nothing of it is written.
  auto late = round;
  late.digest = "late";
  late.story_date = NaiveDate::from_ymd_opt(2027, 6, 1).value_or(NaiveDate{});
  const auto again = co_await story::persist_round(pool, id(B1), id(C1), late);
  REQUIRE_FALSE(again.has_value());
  CHECK(again.error().kind == ErrorKind::RowNotFound);
  const auto second = co_await row<Log>(pool, log);
  CHECK(second == first);
  const auto unchanged = co_await ok(story::load_insight_row(pool, id(B1)));
  CHECK(unchanged == stored);
}

// A round of `...b1` with one event, on the claim `claimed_at`.
story::StoryRound a_round(Timestamp claimed_at) {
  const StoryInsight blank_life;
  return story::StoryRound{
      .insight = blank_life,
      .digest = "近况",
      .events = {{.category = "life", .content = "e1", .embedding = unit(7)}},
      .story_date = NaiveDate::from_ymd_opt(2026, 12, 20).value_or(NaiveDate{}),
      .retention_days = 30,
      .claimed_at = claimed_at,
  };
}

// The start of the statement of the one session that waits for a lock.
constexpr std::string_view WAITING = "SELECT left(query, 40) FROM pg_stat_activity WHERE datname = "
                                     "current_database() AND wait_event_type = 'Lock'";
// The rows left of the story of `...c1`.
constexpr std::string_view LEFT =
    "SELECT (SELECT count(*) FROM engine.persona_story_insights) + (SELECT count(*) FROM "
    "engine.persona_story_events) + (SELECT count(*) FROM engine.persona_story_memories)";

// Erases `...c1` once a session waits for a lock with the statement that starts with `at`.
asio::awaitable<erasure::EraseReport> erase_once_waiting(Pool pool, std::string_view at) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await wait_for_lock_wait(pool);
  const auto waiting = co_await scalar<std::string>(pool, std::string(WAITING));
  CHECK(waiting.starts_with(at));
  co_return co_await ok(erasure::erase_user(pool, id(C1)));
}

// The same, then the locks of `holder` are let go.
asio::awaitable<erasure::EraseReport> erase_then_commit(Pool pool, std::string_view at,
                                                        eros::store::Connection* holder) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto report = co_await erase_once_waiting(pool, at);
  co_await ok(eros::store::commit(*holder));
  co_return report;
}

// An erasure that runs from start to end while a round has written its event and not committed: the
// round finds its row gone, and is rolled back.
asio::awaitable<void> erased_before_the_update(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ENROLLED));
  co_await ok(story::ensure_insight_rows(pool, 8));
  const auto due = co_await claim(pool);
  REQUIRE(due.size() == 1);
  const auto round = a_round(std::get<2>(due.front()));

  // The event's foreign key waits for the persona's row, with the event itself written.
  auto holder = co_await hold(pool, "SELECT 1 FROM engine.persona_instances FOR UPDATE");
  using asio::experimental::awaitable_operators::operator&&;
  const auto [persisted, report] =
      co_await (story::persist_round(pool, id(B1), id(C1), round) &&
                erase_then_commit(pool, "INSERT INTO engine.persona_story_events", &*holder));
  REQUIRE_FALSE(persisted.has_value());
  CHECK(persisted.error().kind == ErrorKind::RowNotFound);
  CHECK(report.deleted.at("persona_story_insights") == 1);
  CHECK(report.deleted.at("persona_story_events") == 0);
  const auto left = co_await scalar<std::int64_t>(pool, std::string(LEFT));
  CHECK(left == 0);
}

// An erasure that reaches the story row after the round: it waits for the round to commit, and then
// deletes what the round wrote.
asio::awaitable<void> erased_after_the_update(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ENROLLED));
  co_await ok(story::ensure_insight_rows(pool, 8));
  const auto due = co_await claim(pool);
  REQUIRE(due.size() == 1);
  const auto round = a_round(std::get<2>(due.front()));

  // The round queues for its story row first, and the erasure behind it.
  auto holder = co_await hold(pool, "SELECT 1 FROM engine.persona_story_insights FOR UPDATE");
  using asio::experimental::awaitable_operators::operator&&;
  const auto [persisted, report] =
      co_await (story::persist_round(pool, id(B1), id(C1), round) &&
                (erase_once_waiting(pool, "UPDATE engine.persona_story_insights") &&
                 commit_once_waited_on(pool, &*holder, 2)));
  CHECK(persisted.has_value());
  CHECK(report.deleted.at("persona_story_insights") == 1);
  CHECK(report.deleted.at("persona_story_memories") == 1);
  CHECK(report.deleted.at("persona_story_events") == 1);
  const auto left = co_await scalar<std::int64_t>(pool, std::string(LEFT));
  CHECK(left == 0);
}

asio::awaitable<void> recalls(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool =
      co_await seeded_pool(std::move(url), std::string(SECOND) + std::string(ENROLLED));
  co_await ok(story::ensure_insight_rows(pool, 8));
  const auto due = co_await claim(pool);
  REQUIRE(due.size() == 2);
  const StoryInsight blank_life;
  for (const auto& [instance, owner, token] : due) {
    const std::string name = instance == id(B1) ? "a" : "b";
    const story::StoryRound round{
        .insight = blank_life,
        .digest = "近况 " + name,
        .events =
            {
                {.category = "life", .content = "far-" + name, .embedding = unit(400)},
                {.category = "life", .content = "near-" + name, .embedding = unit(42)},
            },
        .story_date = NaiveDate::from_ymd_opt(2026, 12, 20).value_or(NaiveDate{}),
        .retention_days = 30,
        .claimed_at = token,
    };
    co_await ok(story::persist_round(pool, instance, owner, round));
  }
  const auto hits = co_await ok(story::search_story_memories(pool, id(C1), id(B1), unit(42), 3));
  CHECK(hits == std::vector<std::string>{"near-a", "far-a"});
  const auto nearest = co_await ok(story::search_story_memories(pool, id(C1), id(B1), unit(42), 1));
  CHECK(nearest == std::vector<std::string>{"near-a"});
  const auto stranger =
      co_await ok(story::search_story_memories(pool, id(C2), id(B1), unit(42), 3));
  CHECK(stranger.empty());

  const auto digest = co_await ok(story::fetch_story_digest(pool, id(C1), id(B1)));
  CHECK(digest == "近况 a");
  const auto not_hers = co_await ok(story::fetch_story_digest(pool, id(C2), id(B1)));
  CHECK_FALSE(not_hers.has_value());
  co_await run_script(pool, "UPDATE engine.persona_story_insights SET digest = E' \\u3000\\n' "
                            "WHERE instance_id = '00000000-0000-0000-0000-0000000000b1'");
  const auto blank = co_await ok(story::fetch_story_digest(pool, id(C1), id(B1)));
  CHECK_FALSE(blank.has_value());
  co_await run_script(pool, "UPDATE engine.world_enrollments SET stories_enabled = false");
  const auto off = co_await ok(story::fetch_story_digest(pool, id(C1), id(B3)));
  CHECK_FALSE(off.has_value());
}

} // namespace

TEST_CASE("repo_story::insight_json") {
  // Every field, in declaration order.
  std::string empty = "{";
  for (const std::string_view field : story::STORY_INSIGHT_FIELDS) {
    const bool list =
        field == "interests" || field == "personality_traits" || field == "deal_breakers";
    empty += std::format(R"({}"{}":{})", empty.size() == 1 ? "" : ",", field, list ? "[]" : "null");
  }
  empty += '}';
  CHECK(json(StoryInsight{}) == empty);
  CHECK(parsed("{}") == empty);

  const auto insight = eros::core::json::from_slice(
      R"({"occupation":"咖啡店店主","interests":["手冲咖啡"],"age_min":25,"age_max":-1,"city":null,"unknown":[1]})",
      &JsonCodec<StoryInsight>::read);
  StoryInsight expected;
  expected.occupation = "咖啡店店主";
  expected.interests = {"手冲咖啡"};
  expected.age_min = 25;
  expected.age_max = -1;
  REQUIRE(insight.has_value());
  CHECK(*insight == expected);

  CHECK(parsed(R"({"age_min":2147483648})") ==
        "invalid value: integer `2147483648`, expected i32 at line 1 column 21");
  CHECK(parsed(R"({"age_min":1.5})") ==
        "invalid type: floating point `1.5`, expected i32 at line 1 column 14");
  CHECK(parsed(R"({"age_min":"25"})") ==
        "invalid type: string \"25\", expected i32 at line 1 column 15");
  CHECK(parsed(R"({"interests":null})") ==
        "invalid type: null, expected a sequence at line 1 column 17");
  CHECK(parsed(R"({"city":"a","city":"b"})") == "duplicate field `city` at line 1 column 18");
  // As a sequence, a list may be missing and the field after it not.
  CHECK(parsed("[null]") ==
        "invalid length 1, expected struct StoryInsight with 25 elements at line 1 column 6");
  CHECK(parsed("[null,null,null,null,null,null,null,null,null,null,null,null,null,null,null]") ==
        "invalid length 17, expected struct StoryInsight with 25 elements at line 1 column 76");
}

TEST_CASE("repo_story::ensure_and_load", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, insight_rows(database.url()));
}

TEST_CASE("repo_story::claim_due", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, claims(database.url()));
}

TEST_CASE("repo_story::claim_due_gates", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, dueness(database.url()));
}

TEST_CASE("repo_story::events", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, story_events(database.url()));
}

TEST_CASE("repo_story::chat_evidence", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, evidence(database.url()));
}

TEST_CASE("repo_story::life_events_window", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, events_window(database.url()));
}

TEST_CASE("repo_story::life_events_told", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, events_told(database.url()));
}

TEST_CASE("repo_story::life_events_kept_out", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, events_kept_out(database.url()));
}

TEST_CASE("repo_story::life_choices", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, choices(database.url()));
}

TEST_CASE("repo_story::affinity_snapshot", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, snapshot(database.url()));
}

TEST_CASE("repo_story::persist_round", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, persists(database.url()));
}

TEST_CASE("repo_story::digest_and_memories", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, recalls(database.url()));
}

TEST_CASE("repo_story::claim_due_batches", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, batches(database.url()));
}

TEST_CASE("repo_story::erasure_before_a_rounds_update", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, erased_before_the_update(database.url()));
}

TEST_CASE("repo_story::erasure_after_a_rounds_update", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, erased_after_the_update(database.url()));
}
