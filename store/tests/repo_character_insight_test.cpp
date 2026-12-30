// SPDX-License-Identifier: MIT
#include "eros/store/repo/character_insight.hpp"

#include "eros/store/error.hpp"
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
namespace character_insight = eros::store::repo::character_insight;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

constexpr std::string_view INSIGHTS = R"(
INSERT INTO engine.character_insights
  (instance_id, location, occupation, current_situation, habits, likes, relationships,
   updated_at)
VALUES ('00000000-0000-0000-0000-0000000000b1', 'Chicago', 'nurse', 'tired', 'runs',
        '{tea,rain}', '{"a sister"}', '2026-12-01T00:00:00Z');
)";

asio::awaitable<void> loads(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(INSIGHTS));
  const auto loaded =
      co_await character_insight::load(pool, id("00000000-0000-0000-0000-0000000000b1"));
  REQUIRE(loaded.has_value());
  CHECK(*loaded == std::optional<character_insight::CharacterInsightsRow>(
                       character_insight::CharacterInsightsRow{
                           .instance_id = id("00000000-0000-0000-0000-0000000000b1"),
                           .location = "Chicago",
                           .occupation = "nurse",
                           .current_situation = "tired",
                           .desires = std::nullopt,
                           .vulnerabilities = std::nullopt,
                           .habits = "runs",
                           .personal_values = std::nullopt,
                           .likes = {"tea", "rain"},
                           .dislikes = {},
                           .relationships = {"a sister"},
                           .updated_at = at("2026-12-01T00:00:00Z"),
                       }));
  const auto none =
      co_await character_insight::load(pool, id("00000000-0000-0000-0000-0000000000b2"));
  REQUIRE(none.has_value());
  CHECK(*none == std::nullopt);

  // A NULL in an array column fails the row's decode, as sqlx's `Vec<String>` does.
  co_await run_script(pool, "UPDATE engine.character_insights SET likes = '{tea,NULL}'");
  const auto broken =
      co_await character_insight::load(pool, id("00000000-0000-0000-0000-0000000000b1"));
  REQUIRE_FALSE(broken.has_value());
  CHECK(broken.error().kind == eros::store::ErrorKind::ColumnDecode);
}

} // namespace

TEST_CASE("repo_character_insight::load", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, loads(database.url()));
}
