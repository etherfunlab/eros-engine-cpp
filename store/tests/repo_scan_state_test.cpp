// SPDX-License-Identifier: MIT
#include "eros/store/repo/scan_state.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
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
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace scan_state = eros::store::repo::scan_state;
using eros::core::Timestamp;
using eros::core::Uuid;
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
  // A row that outlived the tombstone is not counted on.
  co_await run_script(pool, "INSERT INTO engine.user_erasures (user_id, erased_at) VALUES "
                            "('00000000-0000-0000-0000-0000000000c1', now())");
  const auto lingering = co_await bump(pool, b1, at("2026-12-01T13:00:00Z"), std::nullopt);
  CHECK(lingering == std::nullopt);
  const auto uncounted =
      co_await row<State>(pool, std::string(STATE) + "'" + std::string(b1) + "'");
  CHECK(uncounted == kept);
  CHECK(scan_state::SCAN_K == 20);
}

constexpr std::chrono::seconds TEN_MIN{600};
constexpr std::chrono::seconds ONE_HOUR{3600};
constexpr std::string_view B1 = "00000000-0000-0000-0000-0000000000b1";
constexpr std::string_view B2 = "00000000-0000-0000-0000-0000000000b2";
// Two more instances, which `MORE` makes.
constexpr std::string_view B3 = "00000000-0000-0000-0000-0000000000b3";
constexpr std::string_view B4 = "00000000-0000-0000-0000-0000000000b4";
constexpr std::string_view MORE = R"(
INSERT INTO engine.persona_instances (id, genome_id, owner_uid) VALUES
  ('00000000-0000-0000-0000-0000000000b3', '00000000-0000-0000-0000-0000000000a1', '00000000-0000-0000-0000-0000000000c3'),
  ('00000000-0000-0000-0000-0000000000b4', '00000000-0000-0000-0000-0000000000a1', '00000000-0000-0000-0000-0000000000c4');
)";
// No such instance.
constexpr std::string_view GONE = "00000000-0000-0000-0000-0000000000ff";

// A state row of `instance` with its cursor at noon, `pending` turns and the last one `idle` ago.
std::string state_sql(std::string_view instance, int pending, std::string_view idle) {
  return "INSERT INTO engine.relationship_scan_state (instance_id, scanned_through_at, "
         "live_from_at, pending_turns, last_turn_at) VALUES ('" +
         std::string(instance) + "', '2026-12-01T12:00:00Z', '2026-12-01T12:00:00Z', " +
         std::to_string(pending) + ", now() - interval '" + std::string(idle) + "');";
}

// Sets `assignments` on the state row of `instance`.
asio::awaitable<void> set(Pool pool, std::string_view instance, std::string assignments) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await run_script(pool, "UPDATE engine.relationship_scan_state SET " + assignments +
                                " WHERE instance_id = '" + std::string(instance) + "'");
}

asio::awaitable<scan_state::ScanState> state(Pool pool, std::string_view instance) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto loaded = co_await ok(scan_state::load(pool, id(instance)));
  co_return must(loaded);
}

asio::awaitable<void> claims(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), state_sql(B1, 19, "1 minute"));
  const Uuid b1 = id(B1);

  const bool short_of_k = co_await ok(scan_state::claim(pool, b1, TEN_MIN, scan_state::SCAN_K));
  CHECK_FALSE(short_of_k);
  const auto unclaimed = co_await state(pool, B1);
  CHECK(unclaimed == scan_state::ScanState{
                         .instance_id = b1,
                         .scanned_through_at = at("2026-12-01T12:00:00Z"),
                         .live_from_at = at("2026-12-01T12:00:00Z"),
                         .pending_turns = 19,
                         .last_turn_at = unclaimed.last_turn_at,
                         .last_scanned_at = std::nullopt,
                         .scan_failures = 0,
                         .claimed_at = std::nullopt,
                         .user_timezone = std::nullopt,
                         .episodes_since_arc = 0,
                         .arc_failures = 0,
                         .backfilled_through_at = std::nullopt,
                     });
  CHECK(unclaimed.last_turn_at.has_value());

  co_await set(pool, B1, "pending_turns = 20");
  const bool taken = co_await ok(scan_state::claim(pool, b1, TEN_MIN, scan_state::SCAN_K));
  CHECK(taken);
  const bool twice = co_await ok(scan_state::claim(pool, b1, TEN_MIN, 1));
  CHECK_FALSE(twice);
  co_await set(pool, B1, "claimed_at = now() - interval '11 minutes'");
  const bool stale = co_await ok(scan_state::claim(pool, b1, TEN_MIN, 1));
  CHECK(stale);
  const bool gone = co_await ok(scan_state::claim(pool, id(GONE), TEN_MIN, 0));
  CHECK_FALSE(gone);
  const auto missing = co_await ok(scan_state::load(pool, id(GONE)));
  CHECK(missing == std::nullopt);

  // A fresh claim stands; one held past the stale window can be refreshed, and is then fresh.
  co_await set(pool, B1, "claimed_at = now() - interval '11 minutes'");
  const bool refreshed = co_await ok(scan_state::refresh_claim(pool, b1));
  CHECK(refreshed);
  const bool fresh = co_await ok(scan_state::claim(pool, b1, TEN_MIN, 1));
  CHECK_FALSE(fresh);
  // A claim that was lost is not refreshed into one.
  co_await ok(scan_state::release_claim(pool, b1));
  const bool released = co_await ok(scan_state::refresh_claim(pool, b1));
  CHECK_FALSE(released);
  const auto kept = co_await state(pool, B1);
  CHECK(kept.claimed_at == std::nullopt);
  CHECK(kept.pending_turns == 20);
  const bool no_row = co_await ok(scan_state::refresh_claim(pool, id(GONE)));
  CHECK_FALSE(no_row);
}

// Two workers claim one row while a third session holds it, so that each has read it unclaimed: one
// wins.
asio::awaitable<void> claims_at_once(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), state_sql(B1, 20, "1 minute"));
  const Uuid b1 = id(B1);
  const std::string lock = "SELECT 1 FROM engine.relationship_scan_state FOR UPDATE";
  using asio::experimental::awaitable_operators::operator&&;

  auto scan_holder = co_await hold(pool, lock);
  const auto [scan_a, scan_b] =
      co_await (scan_state::claim(pool, b1, TEN_MIN, scan_state::SCAN_K) &&
                (scan_state::claim(pool, b1, TEN_MIN, scan_state::SCAN_K) &&
                 commit_once_waited_on(pool, &*scan_holder, 2)));
  REQUIRE(scan_a.has_value());
  REQUIRE(scan_b.has_value());
  CHECK(*scan_a != *scan_b);

  co_await set(pool, B1, "claimed_at = NULL");
  auto backfill_holder = co_await hold(pool, lock);
  const auto [backfill_a, backfill_b] =
      co_await (scan_state::claim_for_backfill(pool, b1, TEN_MIN) &&
                (scan_state::claim_for_backfill(pool, b1, TEN_MIN) &&
                 commit_once_waited_on(pool, &*backfill_holder, 2)));
  REQUIRE(backfill_a.has_value());
  REQUIRE(backfill_b.has_value());
  CHECK(*backfill_a != *backfill_b);
}

// More rows due than the batch: the longest-waiting go first.
asio::awaitable<void> due_batches(std::string url) {
  std::string rows(MORE);
  rows += state_sql(B1, 3, "2 hours");
  rows += state_sql(B2, 3, "5 hours");
  rows += state_sql(B3, 3, "3 hours");
  rows += state_sql(B4, 3, "4 hours");
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::move(rows));
  auto first = co_await ok(scan_state::claim_due(pool, ONE_HOUR, TEN_MIN, 2));
  std::ranges::sort(first);
  CHECK(first == std::vector<Uuid>{id(B2), id(B4)});
  auto second = co_await ok(scan_state::claim_due(pool, ONE_HOUR, TEN_MIN, 2));
  std::ranges::sort(second);
  CHECK(second == std::vector<Uuid>{id(B1), id(B3)});
}

asio::awaitable<void> due_claims(std::string url) {
  std::string rows(MORE);
  rows += state_sql(B1, 3, "3 hours");
  rows += state_sql(B2, 5, "2 hours");
  rows += state_sql(B3, 2, "4 hours");
  rows += state_sql(B4, 9, "10 minutes");
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::move(rows));

  // A row another session holds is passed over, not waited for: the longest-waiting one here.
  auto holder = co_await ok(pool.acquire());
  co_await ok(eros::store::begin(*holder));
  co_await ok(eros::store::execute_script(
      *holder, "SELECT 1 FROM engine.relationship_scan_state WHERE instance_id = "
               "'00000000-0000-0000-0000-0000000000b1' FOR UPDATE"));
  const auto passed_over = co_await ok(scan_state::claim_due(pool, ONE_HOUR, TEN_MIN, 10));
  CHECK(passed_over == std::vector<Uuid>{id(B2)});
  co_await ok(eros::store::rollback(*holder));

  // Two sweepers at once share the due rows between them.
  co_await run_script(pool, "UPDATE engine.relationship_scan_state SET claimed_at = NULL");
  using asio::experimental::awaitable_operators::operator&&;
  auto [first, second] = co_await (scan_state::claim_due(pool, ONE_HOUR, TEN_MIN, 10) &&
                                   scan_state::claim_due(pool, ONE_HOUR, TEN_MIN, 10));
  REQUIRE(first.has_value());
  REQUIRE(second.has_value());
  std::vector<Uuid> both = *first;
  both.insert(both.end(), second->begin(), second->end());
  std::ranges::sort(both);
  CHECK(both == std::vector<Uuid>{id(B1), id(B2)});
  const auto none = co_await ok(scan_state::claim_due(pool, ONE_HOUR, TEN_MIN, 10));
  CHECK(none.empty());

  // One at a time, the longest-waiting first; a stale claim is taken over.
  co_await run_script(pool, "UPDATE engine.relationship_scan_state SET claimed_at = now() - "
                            "interval '11 minutes'");
  const auto oldest = co_await ok(scan_state::claim_due(pool, ONE_HOUR, TEN_MIN, 1));
  CHECK(oldest == std::vector<Uuid>{id(B1)});
}

asio::awaitable<void> settles(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), state_sql(B1, 25, "2 hours"));
  const Uuid b1 = id(B1);
  const Timestamp later = at("2026-12-01T13:00:00Z");

  // An unclaimed row is settled by neither.
  const auto before = co_await state(pool, B1);
  const bool unclaimed = co_await ok(scan_state::finish_scan_ok(pool, b1, later, 5));
  CHECK_FALSE(unclaimed);
  co_await ok(scan_state::finish_scan_failed(pool, b1, later, 5));
  const auto untouched = co_await state(pool, B1);
  CHECK(untouched == before);

  co_await set(pool, B1, "scan_failures = 2, claimed_at = now()");
  const bool settled = co_await ok(scan_state::finish_scan_ok(pool, b1, later, 20));
  CHECK(settled);
  const auto after = co_await state(pool, B1);
  CHECK(after.scanned_through_at == later);
  CHECK(after.live_from_at == before.live_from_at);
  CHECK(after.pending_turns == 5);
  CHECK(after.scan_failures == 0);
  CHECK(after.claimed_at == std::nullopt);
  CHECK(after.last_scanned_at.has_value());
  CHECK(after.last_turn_at == before.last_turn_at);

  // An older bound keeps the cursor, and the count stops at zero.
  co_await set(pool, B1, "claimed_at = now()");
  const bool older =
      co_await ok(scan_state::finish_scan_ok(pool, b1, at("2026-12-01T12:30:00Z"), 99));
  CHECK(older);
  const auto floor = co_await state(pool, B1);
  CHECK(floor.scanned_through_at == later);
  CHECK(floor.pending_turns == 0);

  // Two failures back off; the third skips the span.
  const Timestamp bound = at("2026-12-01T14:00:00Z");
  co_await set(pool, B1, "pending_turns = 5, last_scanned_at = NULL");
  for (std::int32_t failures = 1; failures < scan_state::MAX_SCAN_FAILURES; ++failures) {
    co_await set(pool, B1, "last_turn_at = now() - interval '2 hours', claimed_at = now()");
    co_await ok(scan_state::finish_scan_failed(pool, b1, bound, 3));
    const auto failed = co_await state(pool, B1);
    CHECK(failed.scan_failures == failures);
    CHECK(failed.scanned_through_at == later);
    CHECK(failed.pending_turns == 5);
    CHECK(failed.claimed_at == std::nullopt);
    CHECK(failed.last_scanned_at == std::nullopt);
    const auto due = co_await ok(scan_state::claim_due(pool, ONE_HOUR, TEN_MIN, 10));
    CHECK(due.empty());
  }
  co_await set(pool, B1, "last_turn_at = '2026-12-01T14:00:00Z', claimed_at = now()");
  co_await ok(scan_state::finish_scan_failed(pool, b1, bound, 3));
  const auto skipped = co_await state(pool, B1);
  CHECK(skipped.scan_failures == 0);
  CHECK(skipped.scanned_through_at == bound);
  CHECK(skipped.pending_turns == 2);
  CHECK(skipped.claimed_at == std::nullopt);
  CHECK(skipped.last_scanned_at.has_value());
  CHECK(skipped.last_turn_at == at("2026-12-01T14:00:00Z"));
}

asio::awaitable<void> arc_counters(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), state_sql(B1, 0, "1 minute"));
  const Uuid b1 = id(B1);
  for (std::int32_t n = 1; n <= 4; ++n) {
    const auto count = co_await ok(scan_state::bump_episodes(pool, b1));
    CHECK(count == n);
  }
  const auto one = co_await ok(scan_state::arc_failed(pool, b1));
  CHECK(one == 1);
  const auto two = co_await ok(scan_state::arc_failed(pool, b1));
  CHECK(two == 2);
  const auto counted = co_await state(pool, B1);
  CHECK(counted.episodes_since_arc == 4);
  CHECK(counted.arc_failures == 2);

  // A reserved fold keeps the streak, which still strikes out on the third failure.
  co_await ok(scan_state::reserve_fold(pool, b1));
  const auto reserved = co_await state(pool, B1);
  CHECK(reserved.episodes_since_arc == 0);
  CHECK(reserved.arc_failures == 2);
  co_await ok(scan_state::bump_episodes(pool, b1));
  const auto three = co_await ok(scan_state::arc_failed(pool, b1));
  CHECK(three == scan_state::MAX_ARC_FAILURES);
  const auto struck_out = co_await state(pool, B1);
  CHECK(struck_out.episodes_since_arc == 0);
  CHECK(struck_out.arc_failures == 0);

  co_await ok(scan_state::bump_episodes(pool, b1));
  co_await ok(scan_state::arc_failed(pool, b1));
  co_await ok(scan_state::fold_episodes(pool, b1));
  const auto folded = co_await state(pool, B1);
  CHECK(folded.episodes_since_arc == 0);
  CHECK(folded.arc_failures == 0);

  // A row that is gone counts nothing.
  const auto no_episode = co_await ok(scan_state::bump_episodes(pool, id(GONE)));
  CHECK(no_episode == 0);
  const auto no_failure = co_await ok(scan_state::arc_failed(pool, id(GONE)));
  CHECK(no_failure == 0);
}

// Rows of `...b1`: text at 1:00, 2:00 and 4:00 (assistant), voice at 3:00, a product answer at
// 5:00, and a row of an archived session at 6:00. One row of `...b2`.
constexpr std::string_view HISTORY = R"(
UPDATE engine.chat_sessions SET classified_at = '2026-12-01T02:00:00Z'
 WHERE id = '00000000-0000-0000-0000-0000000000d1';
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel, archived) VALUES
  ('00000000-0000-0000-0000-0000000000d3', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'text', true),
  ('00000000-0000-0000-0000-0000000000d4', '00000000-0000-0000-0000-0000000000c2',
   '00000000-0000-0000-0000-0000000000b2', 'text', false);
INSERT INTO engine.chat_messages (session_id, role, content, channel, sent_at) VALUES
  ('00000000-0000-0000-0000-0000000000d1', 'user', 'a', NULL, '2026-12-01T01:00:00Z'),
  ('00000000-0000-0000-0000-0000000000d1', 'user', 'b', NULL, '2026-12-01T02:00:00Z'),
  ('00000000-0000-0000-0000-0000000000d2', 'user', 'c', 'voice', '2026-12-01T03:00:00Z'),
  ('00000000-0000-0000-0000-0000000000d1', 'assistant', 'd', NULL, '2026-12-01T04:00:00Z'),
  ('00000000-0000-0000-0000-0000000000d1', 'assistant', 'e', 'product_qa', '2026-12-01T05:00:00Z'),
  ('00000000-0000-0000-0000-0000000000d3', 'user', 'f', NULL, '2026-12-01T06:00:00Z'),
  ('00000000-0000-0000-0000-0000000000d4', 'user', 'g', NULL, '2026-12-01T01:00:00Z');
)";

asio::awaitable<void> backfills(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(HISTORY));
  const Uuid b1 = id(B1);
  const Uuid b2 = id(B2);
  using Counts = std::vector<std::tuple<Uuid, std::int64_t>>;

  // No state row: the whole history counts.
  const auto all =
      co_await ok(scan_state::instances_with_history(pool, 1, std::nullopt, std::nullopt, true));
  CHECK(all == Counts{{b1, 4}, {b2, 1}});
  const auto text =
      co_await ok(scan_state::instances_with_history(pool, 2, std::nullopt, std::nullopt, false));
  CHECK(text == Counts{{b1, 3}});
  const auto limited =
      co_await ok(scan_state::instances_with_history(pool, 1, 1, std::nullopt, true));
  CHECK(limited == Counts{{b1, 4}});
  const auto only =
      co_await ok(scan_state::instances_with_history(pool, 1, std::nullopt, b2, true));
  CHECK(only == Counts{{b2, 1}});

  // The cursor opens at the newest live row.
  const bool unopened = co_await ok(scan_state::claim_for_backfill(pool, b1, TEN_MIN));
  CHECK_FALSE(unopened);
  const bool created = co_await ok(scan_state::ensure_for_backfill(pool, b1));
  CHECK(created);
  const bool again = co_await ok(scan_state::ensure_for_backfill(pool, b1));
  CHECK_FALSE(again);
  const bool silent = co_await ok(scan_state::ensure_for_backfill(pool, id(GONE)));
  CHECK_FALSE(silent);
  const auto opened = co_await state(pool, B1);
  CHECK(opened.scanned_through_at == at("2026-12-01T04:00:00Z"));
  CHECK(opened.live_from_at == at("2026-12-01T04:00:00Z"));
  CHECK(opened.pending_turns == 0);
  CHECK(opened.last_turn_at == std::nullopt);
  CHECK(opened.backfilled_through_at == std::nullopt);

  // Only the claim holder settles, and the claim needs nothing pending.
  const Timestamp one_o_clock = at("2026-12-01T01:00:00Z");
  const bool unclaimed = co_await ok(scan_state::set_backfilled_through(pool, b1, one_o_clock));
  CHECK_FALSE(unclaimed);
  const bool claimed = co_await ok(scan_state::claim_for_backfill(pool, b1, TEN_MIN));
  CHECK(claimed);
  const bool held = co_await ok(scan_state::claim_for_backfill(pool, b1, TEN_MIN));
  CHECK_FALSE(held);
  const bool marked = co_await ok(scan_state::set_backfilled_through(pool, b1, one_o_clock));
  CHECK(marked);
  const auto after = co_await state(pool, B1);
  CHECK(after.backfilled_through_at == one_o_clock);
  CHECK(after.claimed_at.has_value());
  co_await set(pool, B1, "claimed_at = now() - interval '11 minutes'");
  const bool stale = co_await ok(scan_state::claim_for_backfill(pool, b1, TEN_MIN));
  CHECK(stale);

  // What is left, up to where live scanning began; the text session was stamped at 2:00.
  co_await run_script(pool, "INSERT INTO engine.chat_messages (session_id, role, content, sent_at) "
                            "VALUES ('00000000-0000-0000-0000-0000000000d1', 'user', 'h', "
                            "'2026-12-01T07:00:00Z')");
  const auto window = co_await ok(scan_state::backfill_window(pool, b1, true));
  const std::vector<scan_state::BackfillRow> left{
      {.sent_at = at("2026-12-01T02:00:00Z"), .assistant = false, .unextracted = false},
      {.sent_at = at("2026-12-01T03:00:00Z"), .assistant = false, .unextracted = true},
      {.sent_at = at("2026-12-01T04:00:00Z"), .assistant = true, .unextracted = true},
  };
  CHECK(window == left);
  const auto without_voice = co_await ok(scan_state::backfill_window(pool, b1, false));
  CHECK(without_voice.size() == 2);

  // An erased owner's history is not read again.
  co_await run_script(pool, "INSERT INTO engine.user_erasures (user_id, erased_at) VALUES "
                            "('00000000-0000-0000-0000-0000000000c2', now())");
  const auto erased =
      co_await ok(scan_state::instances_with_history(pool, 1, std::nullopt, b2, true));
  CHECK(erased.empty());
  const bool unopenable = co_await ok(scan_state::ensure_for_backfill(pool, b2));
  CHECK_FALSE(unopenable);
}

} // namespace

TEST_CASE("repo_scan_state::bump", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, bumps(database.url()));
}

TEST_CASE("repo_scan_state::claim", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, claims(database.url()));
}

TEST_CASE("repo_scan_state::claim_due", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, due_claims(database.url()));
}

TEST_CASE("repo_scan_state::finish_scan", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, settles(database.url()));
}

TEST_CASE("repo_scan_state::arc_counters", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, arc_counters(database.url()));
}

TEST_CASE("repo_scan_state::backfill", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, backfills(database.url()));
}

TEST_CASE("repo_scan_state::two_claims_at_once", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, claims_at_once(database.url()));
}

TEST_CASE("repo_scan_state::claim_due_batches", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, due_batches(database.url()));
}
