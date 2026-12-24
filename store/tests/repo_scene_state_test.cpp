// SPDX-License-Identifier: MIT
#include "eros/store/repo/scene_state.hpp"

#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace scene_state = eros::store::repo::scene_state;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

// The place was written at 10:00 by a turn sent at 09:59, the outfit at 10:30 by a turn sent at
// 10:20. The user row `...f1` was sent at 10:10.
constexpr std::string_view SCENE = R"(
INSERT INTO engine.chat_scene_state
  (instance_id, place, place_at, place_turn_at, outfit, outfit_source, outfit_wear, outfit_at,
   outfit_turn_at)
VALUES ('00000000-0000-0000-0000-0000000000b1', 'cafe', '2026-12-01T10:00:00Z',
        '2026-12-01T09:59:00Z', 'dress', 'engine', NULL, '2026-12-01T10:30:00.9Z',
        '2026-12-01T10:20:00Z');
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000d1', 'user', 'hi',
   '2026-12-01T10:10:00Z');
)";

asio::awaitable<void> befores(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(SCENE));
  const auto b1 = id("00000000-0000-0000-0000-0000000000b1");

  // At the user row's moment: the outfit was stamped by a later turn, and is absent.
  const auto at_message = co_await scene_state::before(
      pool, b1, id("00000000-0000-0000-0000-0000000000f1"), at("2026-12-31T00:00:00Z"));
  REQUIRE(at_message.has_value());
  CHECK(*at_message == scene_state::SceneBefore{
                           .place = scene_state::StoredPlace{.place = "cafe", .seconds_ago = 600},
                           .outfit = std::nullopt,
                       });

  // An unknown message falls back to `now`; a write after the moment is zero seconds old.
  const auto later = co_await scene_state::before(
      pool, b1, id("00000000-0000-0000-0000-0000000000f9"), at("2026-12-01T11:00:00.5Z"));
  REQUIRE(later.has_value());
  CHECK(*later == scene_state::SceneBefore{
                      .place = scene_state::StoredPlace{.place = "cafe", .seconds_ago = 3600},
                      .outfit =
                          scene_state::StoredOutfit{
                              .clothing = "dress",
                              .source = "engine",
                              .wear = std::nullopt,
                              .seconds_ago = 1799,
                          },
                  });
  const auto early =
      co_await scene_state::before(pool, b1, std::nullopt, at("2026-12-01T10:25:00Z"));
  REQUIRE(early.has_value());
  CHECK(early->outfit == std::optional<scene_state::StoredOutfit>(scene_state::StoredOutfit{
                             .clothing = "dress",
                             .source = "engine",
                             .wear = std::nullopt,
                             .seconds_ago = 0,
                         }));

  // No row: nothing.
  const auto none = co_await scene_state::before(pool, id("00000000-0000-0000-0000-0000000000b2"),
                                                 std::nullopt, at("2026-12-01T11:00:00Z"));
  REQUIRE(none.has_value());
  CHECK(*none == scene_state::SceneBefore{});

  // A row with only an outfit: the place's age reads 0 and the place is absent.
  co_await run_script(pool, "UPDATE engine.chat_scene_state SET place = NULL, place_at = NULL, "
                            "place_turn_at = NULL");
  const auto outfit_only =
      co_await scene_state::before(pool, b1, std::nullopt, at("2026-12-01T11:00:00Z"));
  REQUIRE(outfit_only.has_value());
  CHECK(outfit_only->place == std::nullopt);
  CHECK(outfit_only->outfit.has_value());
}

} // namespace

TEST_CASE("repo_scene_state::before", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, befores(database.url()));
}
