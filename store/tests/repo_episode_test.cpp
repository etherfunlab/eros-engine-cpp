// SPDX-License-Identifier: MIT
#include "eros/store/repo/episode.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "support/background.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace episode = eros::store::repo::episode;
using eros::core::Uuid;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::finish;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::start;
using eros::store::testing::TestDatabase;
using eros::store::testing::wait_for_lock_wait;

// Four episodes of `...b1`, two ending at one instant, and one of `...b2`.
constexpr std::string_view EPISODES = R"(
INSERT INTO engine.relationship_episodes
  (id, instance_id, summary, started_at, ended_at, folded, generation_id, created_at)
VALUES
  ('00000000-0000-0000-0000-0000000000e1', '00000000-0000-0000-0000-0000000000b1', 'one',
   '2026-12-01T00:00:00Z', '2026-12-01T01:00:00Z', true, 'g1', '2026-12-05T00:00:00Z'),
  ('00000000-0000-0000-0000-0000000000e2', '00000000-0000-0000-0000-0000000000b1', 'two',
   '2026-12-02T00:00:00Z', '2026-12-02T01:00:00Z', false, NULL, '2026-12-05T00:00:00Z'),
  ('00000000-0000-0000-0000-0000000000e3', '00000000-0000-0000-0000-0000000000b1', 'three',
   '2026-12-02T00:30:00Z', '2026-12-02T01:00:00Z', false, NULL, '2026-12-05T00:00:00Z'),
  ('00000000-0000-0000-0000-0000000000e4', '00000000-0000-0000-0000-0000000000b1', 'four',
   '2026-12-03T00:00:00Z', '2026-12-03T01:00:00Z', false, NULL, '2026-12-05T00:00:00Z'),
  ('00000000-0000-0000-0000-0000000000e5', '00000000-0000-0000-0000-0000000000b2', 'other',
   '2026-12-04T00:00:00Z', '2026-12-04T01:00:00Z', false, NULL, '2026-12-05T00:00:00Z');
)";

std::vector<Uuid> ids_of(const std::vector<episode::EpisodeRow>& rows) {
  std::vector<Uuid> ids;
  ids.reserve(rows.size());
  for (const auto& r : rows) {
    ids.push_back(r.id);
  }
  return ids;
}

asio::awaitable<void> recents(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(EPISODES));
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  // Newest three by (ended_at, id), oldest first: e2 and e3 tie on ended_at, e3 the larger id.
  const auto three = co_await episode::recent(pool, b1, 3);
  REQUIRE(three.has_value());
  CHECK(ids_of(*three) == std::vector<Uuid>{id("00000000-0000-0000-0000-0000000000e2"),
                                            id("00000000-0000-0000-0000-0000000000e3"),
                                            id("00000000-0000-0000-0000-0000000000e4")});
  const auto all = co_await episode::recent(pool, b1, 10);
  REQUIRE(all.has_value());
  REQUIRE(all->size() == 4);
  CHECK(all->front() == episode::EpisodeRow{
                            .id = id("00000000-0000-0000-0000-0000000000e1"),
                            .instance_id = b1,
                            .summary = "one",
                            .started_at = at("2026-12-01T00:00:00Z"),
                            .ended_at = at("2026-12-01T01:00:00Z"),
                            .first_message_id = std::nullopt,
                            .last_message_id = std::nullopt,
                            .folded = true,
                            .generation_id = "g1",
                            .created_at = at("2026-12-05T00:00:00Z"),
                        });
  const auto none = co_await episode::recent(pool, id("00000000-0000-0000-0000-0000000000c9"), 3);
  REQUIRE(none.has_value());
  CHECK(none->empty());
}

// `n` copies of `s`.
std::string repeated(std::string_view s, std::size_t n) {
  std::string out;
  for (std::size_t i = 0; i < n; ++i) {
    out += s;
  }
  return out;
}

void lines() {
  CHECK(episode::one_line("  a\r\n\nb   c\n") == "a b c");
  CHECK(episode::one_line("a\tb") == "a\tb");
  CHECK(episode::one_line("\n \r").empty());
}

episode::EpisodeInsert insert_of(std::string summary) {
  return episode::EpisodeInsert{
      .instance_id = id("00000000-0000-0000-0000-0000000000b1"),
      .summary = std::move(summary),
      .started_at = at("2026-12-01T00:00:00Z"),
      .ended_at = at("2026-12-01T01:00:00Z"),
      .first_message_id = std::nullopt,
      .last_message_id = std::nullopt,
      .generation_id = "g7",
  };
}

asio::awaitable<void> inserts_and_folds(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url),
                                         "INSERT INTO engine.relationship_scan_state (instance_id, "
                                         "scanned_through_at, live_from_at) VALUES "
                                         "('00000000-0000-0000-0000-0000000000b1', now(), now());");
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  // No claim, nothing written.
  const auto unclaimed = co_await episode::insert_if_claimed(pool, insert_of("x"));
  REQUIRE(unclaimed.has_value());
  CHECK(*unclaimed == std::nullopt);
  co_await run_script(pool, "UPDATE engine.relationship_scan_state SET claimed_at = now()");
  // Cut by characters, after the lines are joined.
  const auto claimed =
      co_await episode::insert_if_claimed(pool, insert_of("好\n" + repeated("天", 500)));
  REQUIRE(claimed.has_value());
  REQUIRE(claimed->has_value());

  co_await run_script(pool, "DELETE FROM engine.relationship_scan_state");
  auto connection = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*connection);
  REQUIRE(begun.has_value());
  const auto second = co_await episode::insert_in_tx(*connection, insert_of(" two\n"));
  REQUIRE(second.has_value());
  const auto committed = co_await eros::store::commit(*connection);
  REQUIRE(committed.has_value());

  co_await run_script(pool, "UPDATE engine.relationship_episodes SET ended_at = "
                            "'2026-12-02T00:00:00Z' WHERE id = '" +
                                second->to_string() + "'");
  const auto unfolded = co_await episode::unfolded(pool, b1);
  REQUIRE(unfolded.has_value());
  CHECK(ids_of(*unfolded) == std::vector<Uuid>{must(*claimed), *second});
  CHECK(unfolded->front().summary == "好 " + repeated("天", episode::EPISODE_MAX_CHARS - 2));
  CHECK(unfolded->back().summary == "two");
  CHECK(unfolded->back().generation_id == std::optional<std::string>("g7"));
  const std::vector<Uuid> absorbed{must(*claimed)};
  const auto folded = co_await episode::mark_folded(pool, absorbed);
  REQUIRE(folded.has_value());
  const auto left = co_await episode::unfolded(pool, b1);
  REQUIRE(left.has_value());
  CHECK(ids_of(*left) == std::vector<Uuid>{*second});
}

// Rows of the text session `...d1` and the voice session `...d2`, a product Q&A row, and one of an
// archived session.
constexpr std::string_view CHAT = R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel, archived) VALUES
  ('00000000-0000-0000-0000-0000000000d3', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'text', true);
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, channel, metadata) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000d1', 'user', 'a',
   '2026-12-01T10:00:00Z', NULL, NULL),
  ('00000000-0000-0000-0000-0000000000f2', '00000000-0000-0000-0000-0000000000d1', 'user', 'b',
   '2026-12-01T10:01:00Z', NULL, '{"k": 1}'),
  ('00000000-0000-0000-0000-0000000000f3', '00000000-0000-0000-0000-0000000000d2', 'assistant',
   'c', '2026-12-01T10:02:00Z', 'voice', NULL),
  ('00000000-0000-0000-0000-0000000000f4', '00000000-0000-0000-0000-0000000000d1', 'user', 'qa',
   '2026-12-01T10:03:00Z', 'product_qa', NULL),
  ('00000000-0000-0000-0000-0000000000f5', '00000000-0000-0000-0000-0000000000d3', 'user', 'gone',
   '2026-12-01T10:04:00Z', NULL, NULL),
  ('00000000-0000-0000-0000-0000000000f6', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   'd', '2026-12-01T10:05:00Z', NULL, NULL),
  ('00000000-0000-0000-0000-0000000000f7', '00000000-0000-0000-0000-0000000000d1', 'user', 'late',
   '2026-12-01T10:06:00Z', NULL, NULL);
)";

asio::awaitable<std::vector<Uuid>> segment(Pool pool, bool include_voice, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto rows = co_await episode::read_segment(
      pool, id("00000000-0000-0000-0000-0000000000b1"), at("2026-12-01T10:00:00Z"),
      at("2026-12-01T10:05:00Z"), include_voice, limit);
  REQUIRE(rows.has_value());
  std::vector<Uuid> ids;
  ids.reserve(rows->size());
  for (const auto& r : *rows) {
    ids.push_back(r.message_id);
  }
  co_return ids;
}

asio::awaitable<void> segments(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(CHAT));
  const Uuid f2 = id("00000000-0000-0000-0000-0000000000f2");
  const Uuid f3 = id("00000000-0000-0000-0000-0000000000f3");
  const Uuid f6 = id("00000000-0000-0000-0000-0000000000f6");
  // After the cursor, up to the bound itself.
  const auto with_voice = co_await segment(pool, true, 10);
  CHECK(with_voice == std::vector<Uuid>{f2, f3, f6});
  const auto text_only = co_await segment(pool, false, 10);
  CHECK(text_only == std::vector<Uuid>{f2, f6});
  const auto limited = co_await segment(pool, true, 2);
  CHECK(limited == std::vector<Uuid>{f2, f3});
  const auto rows = co_await episode::read_segment(pool, id("00000000-0000-0000-0000-0000000000b1"),
                                                   at("2026-12-01T10:00:00Z"),
                                                   at("2026-12-01T10:02:00Z"), true, 10);
  REQUIRE(rows.has_value());
  REQUIRE(rows->size() == 2);
  CHECK(rows->at(0) == episode::ScanRow{
                           .message_id = f2,
                           .session_id = id("00000000-0000-0000-0000-0000000000d1"),
                           .role = "user",
                           .content = "b",
                           .channel = std::nullopt,
                           .sent_at = at("2026-12-01T10:01:00Z"),
                           .metadata = eros::core::Value{{"k", 1}},
                       });
  CHECK(rows->at(1).channel == std::optional<std::string>("voice"));
  CHECK(rows->at(1).metadata == eros::core::Value::object());
}

// A claim-guarded write waits for the transaction that deletes the claim, and then writes nothing.
asio::awaitable<void> insert_waits(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const Pool pool = co_await seeded_pool(
      std::move(url),
      "INSERT INTO engine.relationship_scan_state (instance_id, scanned_through_at, live_from_at, "
      "claimed_at) VALUES ('00000000-0000-0000-0000-0000000000b1', now(), now(), now());");
  auto erasing = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*erasing);
  REQUIRE(begun.has_value());
  const auto erased =
      co_await eros::store::query("DELETE FROM engine.relationship_scan_state").execute(*erasing);
  REQUIRE(erased.has_value());

  const auto writing = start(executor, episode::insert_if_claimed(pool, insert_of("talked")));
  co_await wait_for_lock_wait(pool);
  CHECK_FALSE(writing->has_value());
  const auto committed = co_await eros::store::commit(*erasing);
  REQUIRE(committed.has_value());
  const auto written = co_await finish(writing);
  REQUIRE(written.has_value());
  CHECK(*written == std::nullopt);
  const auto rows =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.relationship_episodes");
  CHECK(rows == 0);
}

} // namespace

TEST_CASE("repo_episode::one_line") { lines(); }

TEST_CASE("repo_episode::recent", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, recents(database.url()));
}

TEST_CASE("repo_episode::insert_cut_claimed_and_folded", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, inserts_and_folds(database.url()));
}

TEST_CASE("repo_episode::read_segment", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, segments(database.url()));
}

TEST_CASE("repo_episode::episode_insert_waits_for_an_uncommitted_state_delete", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, insert_waits(database.url()));
}
