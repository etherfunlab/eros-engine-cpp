// SPDX-License-Identifier: MIT
#include "eros/store/repo/episode.hpp"

#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace episode = eros::store::repo::episode;
using eros::core::Uuid;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::run;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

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

} // namespace

TEST_CASE("repo_episode::recent", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, recents(database.url()));
}
