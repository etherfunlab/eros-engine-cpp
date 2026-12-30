// SPDX-License-Identifier: MIT
#include "eros/store/repo/scan_state.hpp"

#include "eros/core/time.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace scan_state = eros::store::repo::scan_state;
using eros::core::Timestamp;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

// Two rows of `...b1`'s sessions before the turn at 10:00, and one after it.
constexpr std::string_view MESSAGES = R"(
INSERT INTO engine.chat_messages (session_id, role, content, sent_at) VALUES
  ('00000000-0000-0000-0000-0000000000d1', 'user', 'a', '2026-12-01T09:00:00Z'),
  ('00000000-0000-0000-0000-0000000000d2', 'assistant', 'b', '2026-12-01T09:30:00Z'),
  ('00000000-0000-0000-0000-0000000000d1', 'user', 'c', '2026-12-01T10:00:00Z');
)";

using State = std::tuple<Timestamp, Timestamp, std::int32_t, std::optional<std::string>, bool>;
constexpr std::string_view STATE =
    "SELECT scanned_through_at, live_from_at, pending_turns, user_timezone, last_turn_at IS NOT "
    "NULL FROM engine.relationship_scan_state WHERE instance_id = ";

asio::awaitable<std::optional<scan_state::Bumped>>
bump(Pool pool, std::string_view instance, Timestamp sent_at, std::optional<std::string> tz) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto bumped = co_await scan_state::bump(pool, id(instance), sent_at, std::move(tz));
  REQUIRE(bumped.has_value());
  co_return *bumped;
}

asio::awaitable<void> bumps(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(MESSAGES));
  constexpr std::string_view b1 = "00000000-0000-0000-0000-0000000000b1";
  constexpr std::string_view b2 = "00000000-0000-0000-0000-0000000000b2";

  const auto first = co_await bump(pool, b1, at("2026-12-01T10:00:00Z"), std::nullopt);
  CHECK(first == std::optional<scan_state::Bumped>(scan_state::Bumped{1, true}));
  const auto created = co_await row<State>(pool, std::string(STATE) + "'" + std::string(b1) + "'");
  CHECK(created ==
        State{at("2026-12-01T09:30:00Z"), at("2026-12-01T09:30:00Z"), 1, std::nullopt, true});

  const auto second =
      co_await bump(pool, b1, at("2026-12-01T11:00:00Z"), std::string("Asia/Taipei"));
  CHECK(second == std::optional<scan_state::Bumped>(scan_state::Bumped{2, false}));
  const auto third = co_await bump(pool, b1, at("2026-12-01T12:00:00Z"), std::nullopt);
  CHECK(third == std::optional<scan_state::Bumped>(scan_state::Bumped{3, false}));
  const auto kept = co_await row<State>(pool, std::string(STATE) + "'" + std::string(b1) + "'");
  CHECK(kept ==
        State{at("2026-12-01T09:30:00Z"), at("2026-12-01T09:30:00Z"), 3, "Asia/Taipei", true});

  // No earlier message: one microsecond before the user row.
  const auto fresh = co_await bump(pool, b2, at("2026-12-01T10:00:00Z"), std::string("UTC"));
  CHECK(fresh == std::optional<scan_state::Bumped>(scan_state::Bumped{1, true}));
  const auto fresh_row =
      co_await row<State>(pool, std::string(STATE) + "'" + std::string(b2) + "'");
  CHECK(fresh_row == State{at("2026-12-01T09:59:59.999999Z"), at("2026-12-01T09:59:59.999999Z"), 1,
                           "UTC", true});

  // An erased owner: nothing counted, nothing created.
  co_await run_script(pool, "DELETE FROM engine.relationship_scan_state WHERE instance_id = "
                            "'00000000-0000-0000-0000-0000000000b2';"
                            "INSERT INTO engine.user_erasures (user_id, erased_at) VALUES "
                            "('00000000-0000-0000-0000-0000000000c2', now())");
  const auto erased = co_await bump(pool, b2, at("2026-12-01T10:00:00Z"), std::nullopt);
  CHECK(erased == std::nullopt);
  const auto rows =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.relationship_scan_state");
  CHECK(rows == 1);
  CHECK(scan_state::SCAN_K == 20);
}

} // namespace

TEST_CASE("repo_scan_state::bump", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, bumps(database.url()));
}
