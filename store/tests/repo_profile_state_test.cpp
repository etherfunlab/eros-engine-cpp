// SPDX-License-Identifier: MIT
#include "eros/store/repo/profile_state.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace profile_state = eros::store::repo::profile_state;
using eros::core::Timestamp;
using eros::core::Uuid;
using eros::store::Pool;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;
using profile_state::ClaimToken;
using profile_state::ProfileState;
using std::chrono::seconds;

constexpr seconds STALE{600};

asio::awaitable<ProfileState> state(Pool pool, Uuid user) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto loaded = co_await profile_state::load(pool, user);
  REQUIRE(loaded.has_value());
  co_return must(*loaded);
}

asio::awaitable<std::optional<ClaimToken>> claim(Pool pool, Uuid user) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto claimed = co_await profile_state::claim(pool, user, STALE);
  REQUIRE(claimed.has_value());
  co_return *claimed;
}

asio::awaitable<void> bump(Pool pool, Uuid user, std::int32_t n) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto bumped = co_await profile_state::bump(pool, user, n);
  REQUIRE(bumped.has_value());
  REQUIRE(bumped->has_value());
}

asio::awaitable<void> claims_and_settles(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const Uuid c1 = id("00000000-0000-0000-0000-0000000000c1");
  const Uuid c2 = id("00000000-0000-0000-0000-0000000000c2");

  const auto unknown = co_await claim(pool, c1);
  CHECK_FALSE(unknown);
  const auto first = co_await profile_state::bump(pool, c1, 3);
  REQUIRE(first.has_value());
  CHECK(*first == std::optional<std::int32_t>(3));
  const auto second = co_await profile_state::bump(pool, c1, 4);
  REQUIRE(second.has_value());
  CHECK(*second == std::optional<std::int32_t>(7));

  // One claim at a time; the token is the stored stamp, to the microsecond.
  const auto taken = co_await claim(pool, c1);
  const ClaimToken token = must(taken);
  const auto claimed = co_await state(pool, c1);
  CHECK(claimed.claimed_at == taken);
  const auto held = co_await claim(pool, c1);
  CHECK_FALSE(held);

  const auto refreshed = co_await profile_state::refresh_claim(pool, c1, token);
  REQUIRE(refreshed.has_value());
  const ClaimToken newer = must(*refreshed);
  CHECK(token < newer);
  // The old token holds nothing any more.
  const auto lost = co_await profile_state::refresh_claim(pool, c1, token);
  REQUIRE(lost.has_value());
  CHECK_FALSE(*lost);
  const auto ignored = co_await profile_state::finish_ok(pool, c1, token);
  REQUIRE(ignored.has_value());
  const auto ignored_failure = co_await profile_state::finish_failed(pool, c1, token);
  REQUIRE(ignored_failure.has_value());
  const auto untouched = co_await state(pool, c1);
  CHECK(untouched.pending_facts == 7);
  CHECK(untouched.rebuild_failures == 0);
  CHECK(untouched.claimed_at == std::optional<Timestamp>(newer));

  co_await run_script(pool, "UPDATE engine.human_profile_state SET rebuild_due = true, "
                            "rebuild_failures = 1");
  const auto finished = co_await profile_state::finish_ok(pool, c1, newer);
  REQUIRE(finished.has_value());
  const auto done = co_await state(pool, c1);
  CHECK(done.pending_facts == 0);
  CHECK(done.rebuild_failures == 0);
  CHECK_FALSE(done.rebuild_due);
  CHECK_FALSE(done.claimed_at);
  CHECK(done.last_rebuilt_at.has_value());
  const auto nothing_pending = co_await claim(pool, c1);
  CHECK_FALSE(nothing_pending);

  // Two failures keep the count and the mark, the third drops both.
  co_await bump(pool, c1, 5);
  co_await run_script(pool, "UPDATE engine.human_profile_state SET rebuild_due = true");
  for (std::int32_t failures = 1; failures <= profile_state::MAX_REBUILD_FAILURES; ++failures) {
    const auto again = co_await claim(pool, c1);
    const auto failed = co_await profile_state::finish_failed(pool, c1, must(again));
    REQUIRE(failed.has_value());
    const auto after = co_await state(pool, c1);
    const bool last = failures == profile_state::MAX_REBUILD_FAILURES;
    CHECK(after.pending_facts == (last ? 0 : 5));
    CHECK(after.rebuild_failures == (last ? 0 : failures));
    CHECK(after.rebuild_due == !last);
    CHECK_FALSE(after.claimed_at);
  }

  // A stale claim is taken over.
  co_await bump(pool, c1, 1);
  co_await run_script(pool, "UPDATE engine.human_profile_state SET claimed_at = now() - interval "
                            "'601 seconds'");
  const auto taken_over = co_await claim(pool, c1);
  CHECK(taken_over.has_value());

  // An erased user is not counted on.
  co_await run_script(pool, "INSERT INTO engine.user_erasures (user_id, erased_at) VALUES "
                            "('00000000-0000-0000-0000-0000000000c2', now())");
  const auto erased = co_await profile_state::bump(pool, c2, 1);
  REQUIRE(erased.has_value());
  CHECK_FALSE(*erased);
  const auto no_row = co_await profile_state::load(pool, c2);
  REQUIRE(no_row.has_value());
  CHECK_FALSE(*no_row);
}

// Users 1 to 7: idle; idle longer; fresh; fresh and due; due with a failure since; idle under a
// live claim; idle with nothing pending.
constexpr std::string_view STATES = R"(
INSERT INTO engine.human_profile_state
  (user_id, pending_facts, last_fact_at, rebuild_due, rebuild_failures, claimed_at)
VALUES
  ('00000000-0000-0000-0000-000000000001', 1, now() - interval '2 hours', false, 0, NULL),
  ('00000000-0000-0000-0000-000000000002', 1, now() - interval '3 hours', false, 0, NULL),
  ('00000000-0000-0000-0000-000000000003', 1, now(), false, 0, NULL),
  ('00000000-0000-0000-0000-000000000004', 1, now(), true, 0, NULL),
  ('00000000-0000-0000-0000-000000000005', 1, now(), true, 1, NULL),
  ('00000000-0000-0000-0000-000000000006', 1, now() - interval '2 hours', false, 0, now()),
  ('00000000-0000-0000-0000-000000000007', 0, now() - interval '2 hours', true, 0, NULL);
)";

asio::awaitable<std::vector<Uuid>> due(Pool pool, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto claimed = co_await profile_state::claim_due(pool, seconds{3600}, STALE, limit);
  REQUIRE(claimed.has_value());
  std::vector<Uuid> users;
  for (const auto& [user, token] : *claimed) {
    const auto stored = co_await state(pool, user);
    CHECK(stored.claimed_at == std::optional<Timestamp>(token));
    users.push_back(user);
  }
  std::ranges::sort(users);
  co_return users;
}

asio::awaitable<void> claims_due(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(STATES));
  // The marked user first, then the longest waiting.
  const auto first = co_await due(pool, 2);
  CHECK(first == std::vector<Uuid>{id("00000000-0000-0000-0000-000000000002"),
                                   id("00000000-0000-0000-0000-000000000004")});
  const auto rest = co_await due(pool, 10);
  CHECK(rest == std::vector<Uuid>{id("00000000-0000-0000-0000-000000000001")});
}

// A state row that outlived its user's erasure is not counted on.
asio::awaitable<void> bump_leaves_an_erased_user_alone(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const Uuid c1 = id("00000000-0000-0000-0000-0000000000c1");
  co_await bump(pool, c1, 2);
  const auto before = co_await state(pool, c1);
  co_await run_script(pool, "INSERT INTO engine.user_erasures (user_id, erased_at) VALUES "
                            "('00000000-0000-0000-0000-0000000000c1', now())");
  const auto bumped = co_await profile_state::bump(pool, c1, 5);
  REQUIRE(bumped.has_value());
  CHECK_FALSE(*bumped);
  const auto after = co_await state(pool, c1);
  CHECK(after.pending_facts == 2);
  CHECK(after.last_fact_at == before.last_fact_at);
}

} // namespace

TEST_CASE("repo_profile_state::claims_and_settles", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, claims_and_settles(database.url()));
}

TEST_CASE("repo_profile_state::claim_due", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, claims_due(database.url()));
}

TEST_CASE("repo_profile_state::bump_leaves_an_erased_users_row_alone", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, bump_leaves_an_erased_user_alone(database.url()));
}
