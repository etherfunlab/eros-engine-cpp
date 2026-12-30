// SPDX-License-Identifier: MIT
#include "eros/store/repo/session_archive.hpp"

#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/pool.hpp"
#include "support/background.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace session_archive = eros::store::repo::session_archive;
using eros::core::Uuid;
using eros::store::Pool;
using eros::store::testing::finish;
using eros::store::testing::id;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::start;
using eros::store::testing::TestDatabase;
using eros::store::testing::wait_for_lock_wait;

asio::awaitable<bool> live(Pool pool, std::string_view session) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto answer = co_await session_archive::is_live(pool, id(session));
  REQUIRE(answer.has_value());
  co_return *answer;
}

asio::awaitable<void> lives(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  constexpr std::string_view d1 = "00000000-0000-0000-0000-0000000000d1";
  constexpr std::string_view d2 = "00000000-0000-0000-0000-0000000000d2";
  const bool d1_live = co_await live(pool, d1);
  CHECK(d1_live);
  const bool unknown = co_await live(pool, "00000000-0000-0000-0000-0000000000d9");
  CHECK_FALSE(unknown);

  // The lock holds the row `FOR SHARE` until the transaction ends.
  auto connection = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*connection);
  REQUIRE(begun.has_value());
  const auto locked = co_await session_archive::lock_live_session(*connection, id(d1));
  REQUIRE(locked.has_value());
  CHECK(*locked);
  const auto held = co_await scalar<std::int64_t>(
      pool, "SELECT count(*) FROM pg_locks l JOIN pg_class c ON c.oid = l.relation "
            "WHERE c.relname = 'chat_sessions' AND l.mode = 'RowShareLock'");
  CHECK(held == 1);
  const auto committed = co_await eros::store::commit(*connection);
  REQUIRE(committed.has_value());
  const auto released = co_await scalar<std::int64_t>(
      pool, "SELECT count(*) FROM pg_locks l JOIN pg_class c ON c.oid = l.relation "
            "WHERE c.relname = 'chat_sessions' AND l.mode = 'RowShareLock'");
  CHECK(released == 0);

  co_await run_script(pool, "UPDATE engine.chat_sessions SET archived = true WHERE id = "
                            "'00000000-0000-0000-0000-0000000000d1'");
  const bool archived = co_await live(pool, d1);
  CHECK_FALSE(archived);
  const auto begun_again = co_await eros::store::begin(*connection);
  REQUIRE(begun_again.has_value());
  const auto not_locked = co_await session_archive::lock_live_session(*connection, id(d1));
  REQUIRE(not_locked.has_value());
  CHECK_FALSE(*not_locked);
  const auto committed_again = co_await eros::store::commit(*connection);
  REQUIRE(committed_again.has_value());

  const bool d2_live = co_await live(pool, d2);
  CHECK(d2_live);
  co_await run_script(pool, "INSERT INTO engine.user_erasures (user_id, erased_at) VALUES "
                            "('00000000-0000-0000-0000-0000000000c1', now())");
  const bool erased = co_await live(pool, d2);
  CHECK_FALSE(erased);
}

// `...b1`'s relationship: a date under way, one about to start, played in `...d5`; a group
// `...d6` it belongs to; two memories, one of the profile layer; a row in every table the archive
// deletes from; the persona's own life; and the same of `...b2`, which nothing may touch.
constexpr std::string_view RELATIONSHIP = R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('00000000-0000-0000-0000-0000000000d3', '00000000-0000-0000-0000-0000000000c2',
   '00000000-0000-0000-0000-0000000000b2', 'text'),
  ('00000000-0000-0000-0000-0000000000d5', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'activity');
INSERT INTO engine.chat_sessions (id, user_id, channel) VALUES
  ('00000000-0000-0000-0000-0000000000d6', '00000000-0000-0000-0000-0000000000c1', 'group');
INSERT INTO engine.chat_session_members (group_session_id, member_session_id) VALUES
  ('00000000-0000-0000-0000-0000000000d6', '00000000-0000-0000-0000-0000000000d1');
INSERT INTO engine.chat_messages (session_id, role, content) VALUES
  ('00000000-0000-0000-0000-0000000000d1', 'user', 'kept');
INSERT INTO engine.persona_events
  (id, instance_id, session_id, event_key, kind, started_at, ends_at) VALUES
  ('00000000-0000-0000-0000-0000000000e1', '00000000-0000-0000-0000-0000000000b1',
   '00000000-0000-0000-0000-0000000000d1', 'k1', 'on_a_date', now() - interval '1 hour',
   now() + interval '1 hour'),
  ('00000000-0000-0000-0000-0000000000e2', '00000000-0000-0000-0000-0000000000b1',
   '00000000-0000-0000-0000-0000000000d1', 'k2', 'on_a_date', now() + interval '1 hour',
   now() + interval '2 hours'),
  ('00000000-0000-0000-0000-0000000000e3', '00000000-0000-0000-0000-0000000000b1',
   '00000000-0000-0000-0000-0000000000d1', 'k3', 'traveling_together', now() - interval '1 hour',
   now() + interval '1 hour');
INSERT INTO engine.activities (session_id, sub_session_id, event_id, duration, place, content)
VALUES
  ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000d5',
   '00000000-0000-0000-0000-0000000000e1', 'mid', 'park', 'walk');
INSERT INTO engine.companion_memories (session_id, user_id, instance_id, content, embedding)
SELECT s.id, s.user_id, i.id, 'm', array_fill(0.5::real, ARRAY[512])::vector
FROM engine.chat_sessions s
JOIN (VALUES ('00000000-0000-0000-0000-0000000000d1'::uuid,
              '00000000-0000-0000-0000-0000000000b1'::uuid),
             ('00000000-0000-0000-0000-0000000000d1', NULL),
             ('00000000-0000-0000-0000-0000000000d3',
              '00000000-0000-0000-0000-0000000000b2')) AS i(session_id, id)
  ON i.session_id = s.id;
INSERT INTO engine.companion_affinity (session_id, user_id, instance_id) VALUES
  ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1'),
  ('00000000-0000-0000-0000-0000000000d3', '00000000-0000-0000-0000-0000000000c2',
   '00000000-0000-0000-0000-0000000000b2');
INSERT INTO engine.character_insights (instance_id) SELECT id FROM engine.persona_instances;
INSERT INTO engine.chat_scene_state (instance_id) SELECT id FROM engine.persona_instances;
INSERT INTO engine.user_insights (instance_id) SELECT id FROM engine.persona_instances;
INSERT INTO engine.relationship_scan_state (instance_id, scanned_through_at, live_from_at)
SELECT id, now(), now() FROM engine.persona_instances;
INSERT INTO engine.relationship_episodes (instance_id, summary, started_at, ended_at)
SELECT id, 'e', now(), now() FROM engine.persona_instances;
INSERT INTO engine.relationship_arcs (instance_id, opening, arc, folded_through)
SELECT id, 'o', 'a', now() FROM engine.persona_instances;
INSERT INTO engine.relationship_journal
  (instance_id, occurred_on, kind, realm, summary, source, recurrence)
SELECT id, '2026-12-01', 'moment', 'real', 's', 'llm', 'none' FROM engine.persona_instances;
INSERT INTO engine.persona_story_insights (instance_id, owner_uid, city, digest)
SELECT id, owner_uid, 'Cork', 'digest' FROM engine.persona_instances;
)";

// How many rows of `...b1` and of `...b2` each table the archive deletes from holds.
constexpr std::string_view LEFT = R"(
SELECT string_agg(t.name || ' ' || t.b1 || '/' || t.b2, ', ' ORDER BY t.name) FROM (
  SELECT name, count(*) FILTER (WHERE instance_id = '00000000-0000-0000-0000-0000000000b1') AS b1,
         count(*) FILTER (WHERE instance_id = '00000000-0000-0000-0000-0000000000b2') AS b2
  FROM (
    SELECT 'affinity' AS name, instance_id FROM engine.companion_affinity
    UNION ALL SELECT 'arcs', instance_id FROM engine.relationship_arcs
    UNION ALL SELECT 'character', instance_id FROM engine.character_insights
    UNION ALL SELECT 'episodes', instance_id FROM engine.relationship_episodes
    UNION ALL SELECT 'journal', instance_id FROM engine.relationship_journal
    UNION ALL SELECT 'memories', instance_id FROM engine.companion_memories
    UNION ALL SELECT 'scan', instance_id FROM engine.relationship_scan_state
    UNION ALL SELECT 'scene', instance_id FROM engine.chat_scene_state
    UNION ALL SELECT 'user', instance_id FROM engine.user_insights
  ) r GROUP BY name
) t
)";

// What stays, and in what state: the open sessions, the group's members, the transcript, the
// profile-layer memories, `...b1`'s city and digest, `...b2`'s digest, its dates still to end, and
// the trip.
using Kept = std::tuple<std::string, std::int64_t, std::int64_t, std::int64_t, std::string,
                        std::string, std::string, std::int64_t, bool>;
constexpr std::string_view KEPT = R"(
SELECT (SELECT string_agg(right(id::text, 2), ',' ORDER BY id) FROM engine.chat_sessions
        WHERE NOT archived),
       (SELECT count(*) FROM engine.chat_session_members),
       (SELECT count(*) FROM engine.chat_messages),
       (SELECT count(*) FROM engine.companion_memories WHERE instance_id IS NULL),
       b1.city, b1.digest, b2.digest,
       (SELECT count(*) FROM engine.persona_events WHERE kind = 'on_a_date'
        AND ends_at > GREATEST(now(), started_at + interval '1 microsecond')),
       (SELECT ends_at > now() FROM engine.persona_events WHERE kind = 'traveling_together')
FROM engine.persona_story_insights b1, engine.persona_story_insights b2
WHERE b1.instance_id = '00000000-0000-0000-0000-0000000000b1'
  AND b2.instance_id = '00000000-0000-0000-0000-0000000000b2'
)";

asio::awaitable<void> archives(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(RELATIONSHIP));
  const Uuid c1 = id("00000000-0000-0000-0000-0000000000c1");
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  const auto seeded = co_await scalar<std::string>(pool, std::string(LEFT));
  CHECK(seeded == "affinity 1/1, arcs 1/1, character 1/1, episodes 1/1, journal 1/1, memories 1/1, "
                  "scan 1/1, scene 1/1, user 1/1");

  // The text, the voice and the date's sessions.
  const auto archived = co_await session_archive::archive_relationship(pool, c1, b1);
  INFO((archived ? std::string() : to_string(archived.error())));
  REQUIRE(archived.has_value());
  CHECK(*archived == 3);
  const std::string left = "affinity 0/1, arcs 0/1, character 0/1, episodes 0/1, journal 0/1, "
                           "memories 0/1, scan 0/1, scene 0/1, user 0/1";
  const auto after = co_await scalar<std::string>(pool, std::string(LEFT));
  CHECK(after == left);
  const Kept kept{"d3,d6", 0, 1, 1, "Cork", "", "digest", 0, true};
  const auto state = co_await row<Kept>(pool, std::string(KEPT));
  CHECK(state == kept);

  // A repeat archives nothing and changes nothing.
  const auto again = co_await session_archive::archive_relationship(pool, c1, b1);
  REQUIRE(again.has_value());
  CHECK(*again == 0);
  const auto still = co_await scalar<std::string>(pool, std::string(LEFT));
  CHECK(still == left);
  const auto same = co_await row<Kept>(pool, std::string(KEPT));
  CHECK(same == kept);
}

// The archive waits on the parent's row, which a transaction opening a date holds; the date's
// sub-session, committed meanwhile, goes with it.
asio::awaitable<void> archive_waits(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const Pool pool = co_await seeded_pool(std::move(url), "");
  auto opening = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*opening);
  REQUIRE(begun.has_value());
  const auto locked = co_await session_archive::lock_live_session(
      *opening, id("00000000-0000-0000-0000-0000000000d1"));
  REQUIRE(locked.has_value());
  CHECK(*locked);
  const auto opened = co_await eros::store::execute_script(*opening, R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('00000000-0000-0000-0000-0000000000d5', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'activity');
INSERT INTO engine.activities (session_id, sub_session_id, duration, place, content) VALUES
  ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000d5', 'short', '海边',
   '散步');
)");
  REQUIRE(opened.has_value());

  const auto archiving =
      start(executor,
            session_archive::archive_relationship(pool, id("00000000-0000-0000-0000-0000000000c1"),
                                                  id("00000000-0000-0000-0000-0000000000b1")));
  co_await wait_for_lock_wait(pool);
  CHECK_FALSE(archiving->has_value());
  const auto committed = co_await eros::store::commit(*opening);
  REQUIRE(committed.has_value());
  const auto archived = co_await finish(archiving);
  REQUIRE(archived.has_value());
  // The text and the voice session, and the date's.
  CHECK(*archived == 3);
  const auto open = co_await scalar<std::int64_t>(
      pool, "SELECT count(*) FROM engine.chat_sessions WHERE NOT archived");
  CHECK(open == 0);
}

} // namespace

TEST_CASE("repo_session_archive::is_live_and_lock", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, lives(database.url()));
}

TEST_CASE("repo_session_archive::archive_relationship_twice", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, archives(database.url()));
}

TEST_CASE("repo_session_archive::archive_takes_a_sub_session_committed_while_it_waited", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, archive_waits(database.url()));
}
