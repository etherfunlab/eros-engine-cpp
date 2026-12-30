// SPDX-License-Identifier: MIT
#include "eros/store/repo/human_insight.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/profile_state.hpp"
#include "support/background.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace human_insight = eros::store::repo::human_insight;
namespace profile_state = eros::store::repo::profile_state;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::run;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;
using profile_state::ClaimToken;

constexpr std::string_view INSIGHTS = R"(
INSERT INTO engine.human_insights
  (user_id, occupation, mbti_guess, interests, deal_breakers, education_level, kinks,
   mental_health, updated_at)
VALUES ('00000000-0000-0000-0000-0000000000c1', 'engineer', 'INTJ', '{chess}',
        '{smoking,lying}', 'master', '{}', 'calm', '2026-12-01T00:00:00Z');
)";

asio::awaitable<void> loads(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(INSIGHTS));
  const auto loaded =
      co_await human_insight::load(pool, id("00000000-0000-0000-0000-0000000000c1"));
  REQUIRE(loaded.has_value());
  human_insight::HumanInsightsRow expected;
  expected.user_id = id("00000000-0000-0000-0000-0000000000c1");
  expected.occupation = "engineer";
  expected.mbti_guess = "INTJ";
  expected.interests = {"chess"};
  expected.deal_breakers = {"smoking", "lying"};
  expected.education_level = "master";
  expected.mental_health = "calm";
  expected.updated_at = at("2026-12-01T00:00:00Z");
  CHECK(*loaded == std::optional<human_insight::HumanInsightsRow>(expected));
  const auto none = co_await human_insight::load(pool, id("00000000-0000-0000-0000-0000000000c2"));
  REQUIRE(none.has_value());
  CHECK(*none == std::nullopt);
}

human_insight::ProjectedColumns jazz() {
  human_insight::ProjectedColumns columns;
  columns.occupation = "nurse";
  columns.interests = {"jazz"};
  columns.education_status = "enrolled";
  return columns;
}

// Claims the user's rebuild with one pending fact.
asio::awaitable<ClaimToken> claimed(Pool pool, Uuid user) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto bumped = co_await profile_state::bump(pool, user, 1);
  REQUIRE(bumped.has_value());
  const auto token = co_await profile_state::claim(pool, user, std::chrono::seconds{600});
  REQUIRE(token.has_value());
  co_return must(*token);
}

asio::awaitable<void> writes(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(INSIGHTS));
  const Uuid c1 = id("00000000-0000-0000-0000-0000000000c1");
  const Uuid c2 = id("00000000-0000-0000-0000-0000000000c2");

  // The whole profile is replaced: what the new one leaves out is cleared.
  const auto replaced = co_await human_insight::replace_profile(pool, c1, jazz());
  REQUIRE(replaced.has_value());
  const auto loaded = co_await human_insight::load(pool, c1);
  REQUIRE(loaded.has_value());
  human_insight::HumanInsightsRow expected;
  expected.user_id = c1;
  expected.occupation = "nurse";
  expected.interests = {"jazz"};
  expected.education_status = "enrolled";
  expected.updated_at = must(*loaded).updated_at;
  CHECK(must(*loaded) == expected);
  CHECK(at("2026-12-01T00:00:00Z") < must(*loaded).updated_at);

  // Without the claim nothing is written, nor cleared.
  const auto unclaimed =
      co_await human_insight::replace_profile_if_claimed(pool, c2, ClaimToken{}, jazz());
  REQUIRE(unclaimed.has_value());
  CHECK_FALSE(*unclaimed);
  const auto unclaimed_clear =
      co_await human_insight::clear_profile_if_claimed(pool, c1, ClaimToken{});
  REQUIRE(unclaimed_clear.has_value());
  CHECK_FALSE(*unclaimed_clear);
  const auto profiles =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.human_insights WHERE "
                                          "interests = '{jazz}'");
  CHECK(profiles == 1);

  // A user without a profile gets none from a clear.
  const ClaimToken second = co_await claimed(pool, c2);
  const auto cleared_none = co_await human_insight::clear_profile_if_claimed(pool, c2, second);
  REQUIRE(cleared_none.has_value());
  CHECK(*cleared_none);
  const auto none = co_await human_insight::load(pool, c2);
  REQUIRE(none.has_value());
  CHECK_FALSE(*none);
  const auto written = co_await human_insight::replace_profile_if_claimed(pool, c2, second, jazz());
  REQUIRE(written.has_value());
  CHECK(*written);

  // One snapshot row per profile.
  const auto snapshots =
      co_await human_insight::snapshot_all_users(pool, at("2026-12-02T00:00:00Z"));
  REQUIRE(snapshots.has_value());
  CHECK(*snapshots == 2);
  const auto snapshot = co_await scalar<std::int64_t>(
      pool, "SELECT count(*) FROM engine.human_insights_snapshot s JOIN engine.human_insights hi "
            "ON hi.user_id = s.user_id AND s.snapshot = to_jsonb(hi) WHERE s.captured_at = "
            "'2026-12-02T00:00:00Z'");
  CHECK(snapshot == 2);

  const auto cleared = co_await human_insight::clear_profile_if_claimed(pool, c2, second);
  REQUIRE(cleared.has_value());
  CHECK(*cleared);
  const auto empty = co_await human_insight::load(pool, c2);
  REQUIRE(empty.has_value());
  human_insight::HumanInsightsRow blank;
  blank.user_id = c2;
  blank.updated_at = must(*empty).updated_at;
  CHECK(must(*empty) == blank);
}

asio::awaitable<void> lists_changes(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), R"(
INSERT INTO engine.human_insights (user_id, updated_at) VALUES
  ('00000000-0000-0000-0000-000000000003', '2026-12-01T00:00:00Z'),
  ('00000000-0000-0000-0000-000000000002', '2026-12-01T00:00:00Z'),
  ('00000000-0000-0000-0000-000000000001', '2026-12-02T00:00:00Z');
)");
  const auto first = co_await human_insight::list_changes(pool, {}, {}, 1);
  REQUIRE(first.has_value());
  REQUIRE(first->size() == 1);
  CHECK(first->front().user_id == id("00000000-0000-0000-0000-000000000002"));
  const auto rest = co_await human_insight::list_changes(pool, first->front().updated_at,
                                                         first->front().user_id, 10);
  REQUIRE(rest.has_value());
  REQUIRE(rest->size() == 2);
  CHECK(rest->at(0).user_id == id("00000000-0000-0000-0000-000000000003"));
  CHECK(rest->at(1).user_id == id("00000000-0000-0000-0000-000000000001"));
}

asio::awaitable<bool> replace_if_claimed(Pool pool, Uuid user, ClaimToken token) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto written =
      co_await human_insight::replace_profile_if_claimed(pool, user, token, jazz());
  REQUIRE(written.has_value());
  co_return *written;
}

// An erasure that has deleted the state row and not yet committed: the write waits for it, then
// finds its claim gone.
asio::awaitable<void> waits_for_an_erasure(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const auto executor = co_await asio::this_coro::executor;
  const Uuid c1 = id("00000000-0000-0000-0000-0000000000c1");
  const ClaimToken token = co_await claimed(pool, c1);
  auto eraser = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*eraser);
  REQUIRE(begun.has_value());
  const auto deleted =
      co_await eros::store::query("DELETE FROM engine.human_profile_state WHERE user_id = $1")
          .bind(c1)
          .execute(*eraser);
  REQUIRE(deleted.has_value());
  CHECK(*deleted == 1);

  const auto writing = eros::store::testing::start(executor, replace_if_claimed(pool, c1, token));
  co_await eros::store::testing::wait_for_lock_wait(pool);
  CHECK_FALSE(writing->has_value());
  const auto committed = co_await eros::store::commit(*eraser);
  REQUIRE(committed.has_value());

  const bool written = co_await eros::store::testing::finish(writing);
  CHECK_FALSE(written);
  const auto profile = co_await human_insight::load(pool, c1);
  REQUIRE(profile.has_value());
  CHECK_FALSE(*profile);
}

} // namespace

TEST_CASE("repo_human_insight::is_placeholder") {
  for (const std::string_view text : {
           "",
           " \t",
           "string",
           "NULL",
           "Unknown",
           "n/A",
           "未知",
           " 无 ",
           "<职业>",
           "「<职业>」",
           "<>",
       }) {
    INFO(text);
    CHECK(human_insight::is_placeholder(text));
  }
  for (const std::string_view text : {"无业", "a <b>", "<b", "strings", "「职业」"}) {
    INFO(text);
    CHECK(!human_insight::is_placeholder(text));
  }
}

TEST_CASE("repo_human_insight::project_profile") {
  Value many = Value::array();
  for (int i = 0; i < 14; ++i) {
    many.push_back("trait " + std::to_string(i));
  }
  const Value profile{
      {"occupation", " nurse "},
      {"mbti_guess", "未知"},
      {"love_values", 3},
      {"family", nullptr},
      {"interests", Value::array({"jazz", "无", 7, "jazz", " jazz", "go"})},
      {"personality_traits", many},
      {"kinks", "none"},
      {"education_level", Value{{"level", "master"}, {"status", "dropped"}}},
      {"unlisted", "x"},
  };
  human_insight::ProjectedColumns expected;
  expected.occupation = " nurse ";
  expected.interests = {"jazz", " jazz", "go"};
  for (int i = 0; i < 12; ++i) {
    expected.personality_traits.push_back("trait " + std::to_string(i));
  }
  expected.education_level = "master";
  CHECK(human_insight::project_profile(profile) == expected);
  CHECK_FALSE(expected.is_empty());

  CHECK(human_insight::project_profile(Value{{"education_level", "master"}}).is_empty());
  CHECK(human_insight::project_profile(Value::array({"occupation"})).is_empty());
  CHECK(human_insight::project_profile(Value{}).is_empty());
}

TEST_CASE("repo_human_insight::replace_and_clear", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, writes(database.url()));
}

TEST_CASE("repo_human_insight::list_changes", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, lists_changes(database.url()));
}

TEST_CASE("repo_human_insight::load", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, loads(database.url()));
}

TEST_CASE("repo_human_insight::replace_waits_for_an_erasure", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, waits_for_an_erasure(database.url()));
}
