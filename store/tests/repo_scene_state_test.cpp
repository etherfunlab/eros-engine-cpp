// SPDX-License-Identifier: MIT
#include "eros/store/repo/scene_state.hpp"

#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace scene_state = eros::store::repo::scene_state;
using eros::core::Uuid;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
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

// What `operation` answers; its error fails the test.
template <class T>
asio::awaitable<T> ok(asio::awaitable<std::expected<T, eros::store::Error>> operation) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto answer = co_await std::move(operation);
  if (!answer) {
    FAIL(eros::store::to_string(answer.error()));
  }
  co_return std::move(*answer);
}

constexpr std::string_view TURNS = R"(
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000d1', 'user', 'hi',
   '2026-12-01T12:00:00Z'),
  ('00000000-0000-0000-0000-0000000000f2', '00000000-0000-0000-0000-0000000000d1', 'user', 'yes',
   '2026-12-01T12:01:00Z'),
  ('00000000-0000-0000-0000-0000000000f3', '00000000-0000-0000-0000-0000000000d1', 'user', 'so',
   '2026-12-01T12:10:00Z');
INSERT INTO engine.llm_generations (generation_id, task) VALUES ('gen-1', 'seed');
)";

constexpr std::string_view B1 = "00000000-0000-0000-0000-0000000000b1";
constexpr std::string_view D1 = "00000000-0000-0000-0000-0000000000d1";
constexpr std::string_view F1 = "00000000-0000-0000-0000-0000000000f1";
constexpr std::string_view F2 = "00000000-0000-0000-0000-0000000000f2";
constexpr std::string_view F3 = "00000000-0000-0000-0000-0000000000f3";

asio::awaitable<bool> set_place(Pool pool, std::string place, std::optional<Uuid> message) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await ok(
      scene_state::set_place_if_live(pool, id(D1), id(B1), std::move(place), message));
}

asio::awaitable<bool> set_outfit(Pool pool, std::string clothing, std::optional<Uuid> message) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await ok(scene_state::set_outfit_if_live(pool, id(D1), id(B1),
                                                        scene_state::OutfitWrite{
                                                            .clothing = std::move(clothing),
                                                            .source = "plan",
                                                            .wear = "favorite",
                                                        },
                                                        message));
}

// What the turn of `message` reads.
asio::awaitable<scene_state::SceneBefore> read_at(Pool pool, std::string_view message) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await ok(scene_state::before(pool, id(B1), id(message), at("2026-12-31T00:00:00Z")));
}

asio::awaitable<void> guarded_writes(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(TURNS));
  // The second turn writes the outfit first; the first turn's place still lands: each fact has
  // its own stamp.
  const bool outfit = co_await set_outfit(pool, "毛衣", id(F2));
  CHECK(outfit);
  const bool place = co_await set_place(pool, "在公司", id(F1));
  CHECK(place);
  const auto second = co_await read_at(pool, F2);
  CHECK(must(second.place).place == "在公司");
  // Written by the clock, long after the reader's moment.
  CHECK(must(second.place).seconds_ago == 0);
  CHECK(second.outfit == std::nullopt);
  const auto first = co_await read_at(pool, F1);
  CHECK(first == scene_state::SceneBefore{});

  // An earlier turn does not overwrite a later one; the same turn does.
  const bool early_outfit = co_await set_outfit(pool, "衬衫", id(F1));
  CHECK_FALSE(early_outfit);
  const bool same_outfit = co_await set_outfit(pool, "睡衣", id(F2));
  CHECK(same_outfit);
  const bool later_place = co_await set_place(pool, "在家", id(F2));
  CHECK(later_place);
  const bool early_place = co_await set_place(pool, "在公司", id(F1));
  CHECK_FALSE(early_place);
  const bool same_place = co_await set_place(pool, "在阳台", id(F2));
  CHECK(same_place);
  co_await run_script(pool, "UPDATE engine.chat_scene_state SET place_at = "
                            "'2026-12-01T12:01:40.5Z', outfit_at = '2026-12-01T12:05:00Z'");
  const auto third = co_await read_at(pool, F3);
  CHECK(third == scene_state::SceneBefore{
                     .place = scene_state::StoredPlace{.place = "在阳台", .seconds_ago = 499},
                     .outfit =
                         scene_state::StoredOutfit{
                             .clothing = "睡衣",
                             .source = "plan",
                             .wear = "favorite",
                             .seconds_ago = 300,
                         },
                 });

  // A writer that answers no message, or one that is gone, is stamped by the clock.
  const bool clocked = co_await set_place(pool, "在路上", std::nullopt);
  CHECK(clocked);
  const bool gone = co_await set_outfit(pool, "", id("00000000-0000-0000-0000-0000000000f9"));
  CHECK(gone);
  const bool by_clock = co_await scalar<bool>(
      pool, "SELECT place_turn_at = place_at AND outfit_turn_at = outfit_at AND outfit = '' "
            "FROM engine.chat_scene_state");
  CHECK(by_clock);
}

asio::awaitable<void> upserts_in_a_transaction(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(TURNS));
  {
    auto connection = (co_await pool.acquire()).value();
    const auto begun = co_await eros::store::begin(*connection);
    REQUIRE(begun.has_value());
    const bool later = co_await ok(scene_state::upsert_place(*connection, id(B1), "在家", id(F2)));
    CHECK(later);
    const bool earlier =
        co_await ok(scene_state::upsert_place(*connection, id(B1), "在公司", id(F1)));
    CHECK_FALSE(earlier);
    // Not committed: the caller's transaction owns the write.
  }
  const auto rolled_back =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.chat_scene_state");
  CHECK(rolled_back == 0);
}

asio::awaitable<void> nothing_once_not_live(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(TURNS));
  co_await run_script(pool, "UPDATE engine.chat_sessions SET archived = true");
  const bool archived_place = co_await set_place(pool, "在家", id(F1));
  CHECK_FALSE(archived_place);
  const bool archived_outfit = co_await set_outfit(pool, "毛衣", id(F1));
  CHECK_FALSE(archived_outfit);
  co_await run_script(pool, "UPDATE engine.chat_sessions SET archived = false; "
                            "INSERT INTO engine.user_erasures (user_id, erased_at) VALUES "
                            "('00000000-0000-0000-0000-0000000000c1', now())");
  const bool erased_place = co_await set_place(pool, "在家", id(F1));
  CHECK_FALSE(erased_place);
  const bool erased_outfit = co_await set_outfit(pool, "毛衣", id(F1));
  CHECK_FALSE(erased_outfit);
  const auto count =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.chat_scene_state");
  CHECK(count == 0);
}

} // namespace

TEST_CASE("repo_scene_state::before", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, befores(database.url()));
}

TEST_CASE("repo_scene_state::set_if_live_keeps_the_later_turn", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, guarded_writes(database.url()));
}

TEST_CASE("repo_scene_state::upsert_place_in_the_callers_transaction", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, upserts_in_a_transaction(database.url()));
}

TEST_CASE("repo_scene_state::writes_nothing_once_the_session_is_not_live", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, nothing_once_not_live(database.url()));
}
