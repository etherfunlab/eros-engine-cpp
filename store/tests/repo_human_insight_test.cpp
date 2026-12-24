// SPDX-License-Identifier: MIT
#include "eros/store/repo/human_insight.hpp"

#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace human_insight = eros::store::repo::human_insight;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::run;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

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

} // namespace

TEST_CASE("repo_human_insight::load", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, loads(database.url()));
}
