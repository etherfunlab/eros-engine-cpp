// SPDX-License-Identifier: MIT
#include "eros/store/repo/erasure.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/profile_state.hpp"
#include "eros/store/repo/session_archive.hpp"
#include "support/background.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace erasure = eros::store::repo::erasure;
namespace profile_state = eros::store::repo::profile_state;
using eros::core::Timestamp;
using eros::core::Uuid;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

Uuid c1() { return id("00000000-0000-0000-0000-0000000000c1"); }

// Something in every table the erasure covers, for the user, instance, session and message whose
// ids end in `cN`, `bN`, `d(N+2)` and `eN`; the audit rows carry content, one of them none.
constexpr std::string_view FOOTPRINT = R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel)
VALUES (:s, :u, :i, 'text');
INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES (:m, :s, 'user', 'hi');
INSERT INTO engine.human_profile_state (user_id, pending_facts, last_fact_at)
VALUES (:u, 1, now());
INSERT INTO engine.human_facts
  (user_id, content, category, domain, evidence_type, temporality, persistence, confidence,
   first_seen_at, last_seen_at)
VALUES (:u, 'tea', 'preference', 'hobby', 'explicit_statement', 'current', 'stable', 'high',
        now(), now());
INSERT INTO engine.human_insights (user_id, interests) VALUES (:u, '{tea}');
INSERT INTO engine.human_insights_snapshot (user_id, snapshot, captured_at)
VALUES (:u, '{"interests": ["tea"]}', now());
INSERT INTO engine.companion_insights_snapshot (user_id, insights, training_level, captured_at)
VALUES (:u, '{"interests": ["tea"]}', 0.5, now());
INSERT INTO engine.companion_memories (user_id, session_id, instance_id, content, embedding)
VALUES (:u, :s, NULL, 'profile', :v), (:u, :s, :i, 'relationship', :v);
INSERT INTO engine.world_enrollments (owner_uid) VALUES (:u);
INSERT INTO engine.world_states (owner_uid, seed, digests) VALUES (:u, '{"a": 1}', '{"b": 2}');
INSERT INTO engine.world_memories (owner_uid, instance_id, content, embedding, script_date)
VALUES (:u, :i, 'script', :v, '2026-12-01');
INSERT INTO engine.world_posts (owner_uid, instance_id, content, scheduled_at)
VALUES (:u, :i, 'post', now());
INSERT INTO engine.world_post_comments (post_id, content)
SELECT id, 'comment' FROM engine.world_posts WHERE owner_uid = :u;
INSERT INTO engine.persona_story_insights (instance_id, owner_uid, city) VALUES (:i, :u, 'Galway');
INSERT INTO engine.persona_story_events (owner_uid, instance_id, category, content, story_date)
VALUES (:u, :i, 'work', 'story', '2026-12-01');
INSERT INTO engine.persona_story_memories
  (owner_uid, instance_id, event_id, content, embedding, story_date)
SELECT :u, :i, id, 'story', :v, '2026-12-01' FROM engine.persona_story_events WHERE owner_uid = :u;
INSERT INTO engine.user_insights (instance_id, location) VALUES (:i, 'Galway');
INSERT INTO engine.user_insights_snapshot (instance_id, snapshot, captured_at)
VALUES (:i, '{"location": "Galway"}', now());
INSERT INTO engine.character_insights (instance_id, location) VALUES (:i, 'Cork');
INSERT INTO engine.character_insights_snapshot (instance_id, snapshot, captured_at)
VALUES (:i, '{"location": "Cork"}', now());
INSERT INTO engine.chat_scene_state (instance_id, place, place_at, place_turn_at)
VALUES (:i, 'at home', now(), now());
INSERT INTO engine.relationship_scan_state (instance_id, scanned_through_at, live_from_at)
VALUES (:i, now(), now());
INSERT INTO engine.relationship_episodes (instance_id, summary, started_at, ended_at)
VALUES (:i, 'a week', '2026-12-01T00:00:00Z', '2026-12-02T00:00:00Z');
INSERT INTO engine.relationship_arcs (instance_id, opening, arc, folded_through)
VALUES (:i, 'met', 'grew', '2026-12-02T00:00:00Z');
INSERT INTO engine.relationship_journal
  (instance_id, occurred_on, kind, realm, summary, source, recurrence)
VALUES (:i, '2026-12-01', 'first_date', 'real', 'dinner', 'llm', 'none');

INSERT INTO engine.human_insights_events (run_id, user_id, stage, status, payload)
VALUES (gen_random_uuid(), :u, 'facts', 'ok', '{"facts": ["tea"]}'),
       (gen_random_uuid(), :u, 'facts', 'parse_error', NULL);
INSERT INTO engine.companion_decision_events (run_id, user_id, status, payload)
VALUES (gen_random_uuid(), :u, 'ok', '{"action": "reply"}');
INSERT INTO engine.chat_images_events
  (source, user_id, session_id, status, inputs, subject, caption, composed_prompt, last_failure,
   attempts)
VALUES ('compose_endpoint', :u, :s, 'ok', '{"a": 1}', 's', 'c', 'p', 'f', 1);
INSERT INTO engine.chat_video_events
  (message_id, status, inputs, prompt, last_failure, finished_at)
VALUES (:m, 'ok', '{"a": 1}', 'p', 'f', now());
INSERT INTO engine.chat_vision_events
  (user_id, session_id, message_id, status, image_url, vision, last_failure, attempts)
VALUES (:u, :s, :m, 'ok', 'https://example.test/a.png', '{"a": 1}', 'f', 1);
INSERT INTO engine.user_insights_events (run_id, instance_id, stage, status, payload)
VALUES (gen_random_uuid(), :i, 'extraction', 'ok', '{"raw": "x"}');
INSERT INTO engine.character_insights_events (run_id, instance_id, stage, status, payload)
VALUES (gen_random_uuid(), :i, 'extraction', 'ok', '{"raw": "x"}');
INSERT INTO engine.chat_scene_events (instance_id, role, status, scene, payload)
VALUES (:i, 'secretary', 'ok', 'at home', '{"user": "x"}');
INSERT INTO engine.companion_affinity
  (session_id, user_id, instance_id, feeling_clause, feeling_clause_at)
VALUES (:s, :u, :i, 'warm', now());
INSERT INTO engine.companion_affinity_events (affinity_id, event_type, context)
SELECT id, 'message', '{"said": "x"}' FROM engine.companion_affinity WHERE user_id = :u;

INSERT INTO engine.relationship_scan_events (instance_id, kind, status) VALUES (:i, 'scan', 'ok');
)";

void replace_all(std::string& text, std::string_view from, std::string_view to) {
  for (std::size_t p = text.find(from); p != std::string::npos;
       p = text.find(from, p + to.size())) {
    text.replace(p, from.size(), to);
  }
}

std::string footprint_of(int n) {
  std::string sql(FOOTPRINT);
  const auto quoted = [](char kind, int digit) {
    return std::format("'00000000-0000-0000-0000-0000000000{}{}'", kind, digit);
  };
  replace_all(sql, ":u", quoted('c', n));
  replace_all(sql, ":i", quoted('b', n));
  replace_all(sql, ":s", quoted('d', n + 2));
  replace_all(sql, ":m", quoted('e', n));
  replace_all(sql, ":v", "array_fill(0::real, ARRAY[512])::vector(512)");
  return sql;
}

constexpr std::string_view USER = "user_id = {0}";
constexpr std::string_view OWNER = "owner_uid = {0}";
constexpr std::string_view INSTANCE =
    "instance_id IN (SELECT id FROM engine.persona_instances WHERE owner_uid = {0})";

struct Table {
  std::string_view name;
  std::string_view scope;
  // True for a row emptied of content; none for a table whose rows are deleted.
  std::string_view blank;
  // How many of the seeded rows an erasure counts.
  std::int64_t touched = 1;
};

constexpr Table emptied(std::string_view name, std::string_view scope, std::int64_t touched = 1) {
  return {.name = name, .scope = scope, .blank = "", .touched = touched};
}

constexpr Table blanked(std::string_view name, std::string_view scope, std::string_view blank,
                        std::int64_t touched = 1) {
  return {.name = name, .scope = scope, .blank = blank, .touched = touched};
}

constexpr auto TABLES = std::to_array<Table>({
    emptied("human_profile_state", USER),
    emptied("human_facts", USER),
    emptied("human_insights", USER),
    emptied("human_insights_snapshot", USER),
    emptied("companion_insights_snapshot", USER),
    emptied("companion_memories", USER, 2),
    emptied("world_memories", OWNER),
    emptied("world_states", OWNER),
    emptied("world_enrollments", OWNER),
    emptied("world_posts", OWNER),
    emptied("persona_story_insights", OWNER),
    emptied("persona_story_memories", OWNER),
    emptied("persona_story_events", OWNER),
    emptied("user_insights", INSTANCE),
    emptied("user_insights_snapshot", INSTANCE),
    emptied("character_insights", INSTANCE),
    emptied("character_insights_snapshot", INSTANCE),
    emptied("chat_scene_state", INSTANCE),
    emptied("relationship_scan_state", INSTANCE),
    emptied("relationship_episodes", INSTANCE),
    emptied("relationship_arcs", INSTANCE),
    emptied("relationship_journal", INSTANCE),
    blanked("human_insights_events", USER, "payload IS NULL"),
    blanked("companion_decision_events", USER, "payload IS NULL"),
    blanked("chat_images_events", USER,
            "inputs = '{}' AND num_nonnulls(subject, caption, composed_prompt, last_failure) = 0"),
    blanked("chat_video_events",
            "message_id IN (SELECT m.id FROM engine.chat_messages m JOIN engine.chat_sessions s ON "
            "s.id = m.session_id WHERE s.user_id = {0})",
            "inputs = '{}' AND num_nonnulls(prompt, last_failure) = 0"),
    blanked("chat_vision_events", USER,
            "image_url = '' AND num_nonnulls(vision, last_failure) = 0"),
    blanked("user_insights_events", INSTANCE, "payload IS NULL"),
    blanked("character_insights_events", INSTANCE, "payload IS NULL"),
    blanked("chat_scene_events", INSTANCE, "num_nonnulls(scene, payload) = 0"),
    blanked("companion_affinity", USER, "num_nonnulls(feeling_clause, feeling_clause_at) = 0"),
    blanked("companion_affinity_events",
            "affinity_id IN (SELECT id FROM engine.companion_affinity WHERE user_id = {0})",
            "context = '{}'"),
    // In neither list: it holds counts and ids only.
    blanked("relationship_scan_events", INSTANCE, "true", 0),
});

// The rows in the user's scope, how many of them are blank, and their text.
using Contents = std::tuple<std::int64_t, std::int64_t, std::string>;

asio::awaitable<std::map<std::string_view, Contents>> contents(Pool pool, int user) {
  std::map<std::string_view, Contents> out;
  const std::string quoted = std::format("'00000000-0000-0000-0000-0000000000c{}'", user);
  for (const Table& table : TABLES) {
    std::string scope(table.scope);
    replace_all(scope, "{0}", quoted);
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    auto rows = co_await row<Contents>(
        pool, std::format("SELECT count(*), count(*) FILTER (WHERE {}), "
                          "COALESCE(string_agg(t::text, ' ' ORDER BY t::text), '') FROM engine.{} "
                          "t WHERE {}",
                          table.blank.empty() ? "false" : table.blank, table.name, scope));
    out.emplace(table.name, std::move(rows));
  }
  co_return out;
}

asio::awaitable<erasure::EraseReport> erase(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto erased = co_await erasure::erase_user(pool, c1());
  if (!erased) {
    FAIL(to_string(erased.error()));
  }
  co_return std::move(*erased);
}

asio::awaitable<std::vector<Timestamp>> tombstones(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto rows = co_await erasure::list_changes(pool, {}, {}, 100);
  REQUIRE(rows.has_value());
  std::vector<Timestamp> stamps;
  for (const auto& tombstone : *rows) {
    CHECK(tombstone.user_id == c1());
    stamps.push_back(tombstone.erased_at);
  }
  co_return stamps;
}

void check_report(const erasure::EraseReport& report) {
  std::size_t deleted = 0;
  std::size_t blanked = 0;
  for (const Table& table : TABLES) {
    INFO(table.name);
    if (table.touched == 0) {
      continue;
    }
    const auto& counts = table.blank.empty() ? report.deleted : report.blanked;
    ++(table.blank.empty() ? deleted : blanked);
    const auto count = counts.find(table.name);
    REQUIRE(count != counts.end());
    CHECK(count->second == table.touched);
  }
  CHECK(report.deleted.size() == deleted);
  CHECK(report.blanked.size() == blanked);
}

asio::awaitable<void> erases(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), footprint_of(1) + footprint_of(2));
  const auto before = co_await contents(pool, 1);
  const auto other_before = co_await contents(pool, 2);

  const auto report = co_await erase(pool);
  check_report(report);
  const auto after = co_await contents(pool, 1);
  for (const Table& table : TABLES) {
    INFO(table.name);
    const auto& [rows_before, blank_before, text_before] = before.at(table.name);
    const auto& [rows, blank, text] = after.at(table.name);
    REQUIRE(rows_before >= 1);
    if (table.touched == 0) {
      CHECK(text == text_before);
    } else if (table.blank.empty()) {
      CHECK(rows == 0);
    } else {
      CHECK(rows_before - blank_before == table.touched);
      CHECK(rows == rows_before);
      CHECK(blank == rows);
    }
  }
  // A post's comments go with it.
  const auto comments =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.world_post_comments");
  CHECK(comments == 1);
  const auto other_after = co_await contents(pool, 2);
  CHECK(other_after == other_before);
  const auto stamps = co_await tombstones(pool);
  CHECK(stamps == std::vector<Timestamp>{report.erased_at});

  // A repeat finds nothing and moves the tombstone forward.
  const auto again = co_await erase(pool);
  const auto zero = [](const auto& entry) { return entry.second == 0; };
  CHECK(std::ranges::all_of(again.deleted, zero));
  CHECK(std::ranges::all_of(again.blanked, zero));
  CHECK(again.deleted.size() == report.deleted.size());
  CHECK(again.blanked.size() == report.blanked.size());
  CHECK(report.erased_at < again.erased_at);
  const auto moved = co_await tombstones(pool);
  CHECK(moved == std::vector<Timestamp>{again.erased_at});
}

asio::awaitable<void> completes_a_failed_erasure(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), footprint_of(1) + R"(
CREATE FUNCTION engine.refuse() RETURNS trigger LANGUAGE plpgsql AS
  $$ BEGIN RAISE EXCEPTION 'refused'; END $$;
CREATE TRIGGER refuse BEFORE DELETE ON engine.relationship_journal
  FOR EACH ROW EXECUTE FUNCTION engine.refuse();
)");
  const auto before = co_await contents(pool, 1);
  const auto failed = co_await erasure::erase_user(pool, c1());
  REQUIRE_FALSE(failed.has_value());
  CHECK(failed.error().message == "refused");
  // The deletes are rolled back, the tombstone stays.
  const auto kept = co_await contents(pool, 1);
  CHECK(kept == before);
  const auto stamps = co_await tombstones(pool);
  CHECK(stamps.size() == 1);

  co_await run_script(pool, "DROP TRIGGER refuse ON engine.relationship_journal");
  const auto report = co_await erase(pool);
  check_report(report);
}

asio::awaitable<void> waits_for_a_guarded_write(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const auto executor = co_await asio::this_coro::executor;
  const Uuid d1 = id("00000000-0000-0000-0000-0000000000d1");
  auto writer = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*writer);
  REQUIRE(begun.has_value());
  const auto live = co_await eros::store::repo::session_archive::lock_live_session(*writer, d1);
  REQUIRE(live.has_value());
  REQUIRE(*live);

  const auto erasing = eros::store::testing::start(executor, erase(pool));
  co_await eros::store::testing::wait_for_lock_wait(pool);
  CHECK_FALSE(erasing->has_value());
  // The tombstone is committed before the deletes.
  const auto stamps = co_await tombstones(pool);
  CHECK(stamps.size() == 1);

  const auto written =
      co_await eros::store::query(
          "INSERT INTO engine.companion_memories (user_id, session_id, content, embedding) VALUES "
          "($1, $2, 'lives in Galway', array_fill(0::real, ARRAY[512])::vector(512))")
          .bind(c1())
          .bind(d1)
          .execute(*writer);
  REQUIRE(written.has_value());
  const auto committed = co_await eros::store::commit(*writer);
  REQUIRE(committed.has_value());

  const auto report = co_await eros::store::testing::finish(erasing);
  CHECK(report.deleted.at("companion_memories") == 1);
  const auto memories =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.companion_memories");
  CHECK(memories == 0);
  const auto live_after = co_await eros::store::repo::session_archive::is_live(pool, d1);
  REQUIRE(live_after.has_value());
  CHECK_FALSE(*live_after);
}

asio::awaitable<void> lists_changes(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), R"(
INSERT INTO engine.user_erasures (user_id, erased_at) VALUES
  ('00000000-0000-0000-0000-000000000003', '2026-12-01T00:00:00Z'),
  ('00000000-0000-0000-0000-000000000002', '2026-12-01T00:00:00Z'),
  ('00000000-0000-0000-0000-000000000001', '2026-12-02T00:00:00Z');
)");
  const Uuid one = id("00000000-0000-0000-0000-000000000001");
  const Uuid two = id("00000000-0000-0000-0000-000000000002");
  const Uuid three = id("00000000-0000-0000-0000-000000000003");
  const auto first = co_await erasure::list_changes(pool, {}, {}, 1);
  REQUIRE(first.has_value());
  const std::vector<erasure::ErasureRow> page{
      {.user_id = two, .erased_at = at("2026-12-01T00:00:00Z")},
  };
  CHECK(*first == page);
  const auto rest = co_await erasure::list_changes(pool, at("2026-12-01T00:00:00Z"), two, 10);
  REQUIRE(rest.has_value());
  const std::vector<erasure::ErasureRow> remaining{
      {.user_id = three, .erased_at = at("2026-12-01T00:00:00Z")},
      {.user_id = one, .erased_at = at("2026-12-02T00:00:00Z")},
  };
  CHECK(*rest == remaining);
}

// What stands before `erase_user` starts: a transaction open on `writer` that has run `writes`.
asio::awaitable<void> write_uncommitted(eros::store::Connection* writer, std::string writes) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto begun = co_await eros::store::begin(*writer);
  REQUIRE(begun.has_value());
  const auto written = co_await eros::store::execute_script(*writer, std::move(writes));
  INFO((written ? std::string() : to_string(written.error())));
  REQUIRE(written.has_value());
}

// A rebuild that holds its claim's row and has written the profile, not yet committed, when the
// erasure starts: the erasure waits on the state row before it looks for a profile.
asio::awaitable<void> waits_for_a_profile_write(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const auto executor = co_await asio::this_coro::executor;
  const auto bumped = co_await profile_state::bump(pool, c1(), 1);
  REQUIRE(bumped.has_value());
  const auto claimed = co_await profile_state::claim(pool, c1(), std::chrono::seconds{600});
  REQUIRE(claimed.has_value());
  REQUIRE(claimed->has_value());
  auto writer = (co_await pool.acquire()).value();
  co_await write_uncommitted(&*writer, R"(
SELECT user_id FROM engine.human_profile_state
WHERE user_id = '00000000-0000-0000-0000-0000000000c1' FOR UPDATE;
INSERT INTO engine.human_insights (user_id, interests)
VALUES ('00000000-0000-0000-0000-0000000000c1', '{jazz}');
)");

  const auto erasing = eros::store::testing::start(executor, erase(pool));
  co_await eros::store::testing::wait_for_lock_wait(pool);
  CHECK_FALSE(erasing->has_value());
  const auto committed = co_await eros::store::commit(*writer);
  REQUIRE(committed.has_value());

  const auto report = co_await eros::store::testing::finish(erasing);
  CHECK(report.deleted.at("human_profile_state") == 1);
  CHECK(report.deleted.at("human_insights") == 1);
  const auto profiles =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.human_insights");
  CHECK(profiles == 0);
}

// The same of the relationship scanner, whose writes read the scan state `FOR KEY SHARE`: the
// erasure waits on that row before it looks at the tables the scanner writes.
asio::awaitable<void> waits_for_a_scanner_write(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), R"(
INSERT INTO engine.relationship_scan_state (instance_id, scanned_through_at, live_from_at)
VALUES ('00000000-0000-0000-0000-0000000000b1', now(), now());
)");
  const auto executor = co_await asio::this_coro::executor;
  auto writer = (co_await pool.acquire()).value();
  co_await write_uncommitted(&*writer, R"(
SELECT 1 FROM engine.relationship_scan_state
WHERE instance_id = '00000000-0000-0000-0000-0000000000b1' FOR KEY SHARE;
INSERT INTO engine.relationship_episodes (instance_id, summary, started_at, ended_at)
VALUES ('00000000-0000-0000-0000-0000000000b1', 'a week', '2026-12-01T00:00:00Z',
        '2026-12-02T00:00:00Z');
INSERT INTO engine.relationship_arcs (instance_id, opening, arc, folded_through)
VALUES ('00000000-0000-0000-0000-0000000000b1', 'met', 'grew', '2026-12-02T00:00:00Z');
INSERT INTO engine.relationship_journal
  (instance_id, occurred_on, kind, realm, summary, source, recurrence)
VALUES ('00000000-0000-0000-0000-0000000000b1', '2026-12-01', 'first_date', 'real', 'dinner',
        'llm', 'none');
)");

  const auto erasing = eros::store::testing::start(executor, erase(pool));
  co_await eros::store::testing::wait_for_lock_wait(pool);
  CHECK_FALSE(erasing->has_value());
  const auto committed = co_await eros::store::commit(*writer);
  REQUIRE(committed.has_value());

  const auto report = co_await eros::store::testing::finish(erasing);
  for (const std::string_view table : {
           "relationship_scan_state",
           "relationship_episodes",
           "relationship_arcs",
           "relationship_journal",
       }) {
    INFO(table);
    CHECK(report.deleted.at(table) == 1);
  }
}

} // namespace

TEST_CASE("repo_erasure::erase_user", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, erases(database.url()));
}

TEST_CASE("repo_erasure::a_repeat_completes_a_failed_erasure", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, completes_a_failed_erasure(database.url()));
}

TEST_CASE("repo_erasure::erase_user_waits_for_a_guarded_write", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, waits_for_a_guarded_write(database.url()));
}

TEST_CASE("repo_erasure::list_changes", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, lists_changes(database.url()));
}

TEST_CASE("repo_erasure::erase_user_waits_for_a_profile_write", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, waits_for_a_profile_write(database.url()));
}

TEST_CASE("repo_erasure::erase_user_waits_for_a_scanner_write", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, waits_for_a_scanner_write(database.url()));
}
