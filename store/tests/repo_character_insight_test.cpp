// SPDX-License-Identifier: MIT
#include "eros/store/repo/character_insight.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace character_insight = eros::store::repo::character_insight;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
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

asio::awaitable<void> applies(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  const Uuid d1 = id("00000000-0000-0000-0000-0000000000d1");

  // None of the fields: no row, no snapshot.
  const Value unrelated{{"mood", "fine"}, {"location", 3}, {"likes", Value::array({1})}};
  const auto nothing = co_await character_insight::apply_extraction(pool, b1, unrelated);
  REQUIRE(nothing.has_value());
  const auto live_nothing =
      co_await character_insight::apply_extraction_if_live(pool, d1, b1, unrelated);
  REQUIRE(live_nothing.has_value());
  CHECK(*live_nothing);
  const auto absent = co_await character_insight::load(pool, b1);
  REQUIRE(absent.has_value());
  CHECK_FALSE(*absent);

  const Value first{
      {"location", "Chicago"},
      {"occupation", "nurse"},
      {"habits", "runs"},
      {"likes", Value::array({"tea", nullptr, "rain"})},
      {"dislikes", Value::array({"noise"})},
  };
  const auto applied = co_await character_insight::apply_extraction_if_live(pool, d1, b1, first);
  REQUIRE(applied.has_value());
  CHECK(*applied);
  // An absent or null scalar and an empty list keep what is stored; an empty string does not.
  const Value second{
      {"location", nullptr},
      {"occupation", "doctor"},
      {"habits", ""},
      {"likes", Value::array()},
      {"dislikes", Value::array({"smoke"})},
  };
  const auto merged = co_await character_insight::apply_extraction(pool, b1, second);
  REQUIRE(merged.has_value());
  const auto loaded = co_await character_insight::load(pool, b1);
  REQUIRE(loaded.has_value());
  const Value stored{
      {"location", "Chicago"},
      {"occupation", "doctor"},
      {"habits", ""},
      {"likes", Value::array({"tea", "rain"})},
      {"dislikes", Value::array({"smoke"})},
  };
  CHECK(character_insight::existing_as_extraction_json(must(*loaded)) == stored);

  // One snapshot per write, the last of them the row as it stands.
  const auto snapshots = co_await scalar<std::int64_t>(
      pool, "SELECT count(*) FROM engine.character_insights_snapshot");
  CHECK(snapshots == 2);
  const auto current = co_await scalar<std::int64_t>(
      pool, "SELECT count(*) FROM engine.character_insights_snapshot s JOIN "
            "engine.character_insights ci ON ci.instance_id = s.instance_id AND s.snapshot = "
            "to_jsonb(ci) AND s.captured_at = ci.updated_at");
  CHECK(current == 1);

  // An archived session writes nothing.
  co_await run_script(pool, "UPDATE engine.chat_sessions SET archived = true");
  const auto refused = co_await character_insight::apply_extraction_if_live(pool, d1, b1, first);
  REQUIRE(refused.has_value());
  CHECK_FALSE(*refused);
  const auto unchanged = co_await character_insight::load(pool, b1);
  REQUIRE(unchanged.has_value());
  CHECK(*unchanged == *loaded);
}

using Stored = std::tuple<Uuid, Uuid, std::optional<Uuid>, std::optional<Uuid>, std::string,
                          std::string, std::optional<Value>, std::optional<std::string>>;

asio::awaitable<void> records(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const Uuid run_id = id("00000000-0000-0000-0000-0000000000e1");
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  const Uuid d1 = id("00000000-0000-0000-0000-0000000000d1");
  const Value payload{{"raw", "x"}};
  character_insight::CharacterInsightEventInsert event{
      .run_id = run_id,
      .instance_id = b1,
      .session_id = d1,
      .message_id = std::nullopt,
      .stage = "structuring",
      .status = "parse_error",
      .payload = std::optional<Value>(payload),
      .generation_id = std::nullopt,
  };
  const auto recorded = co_await character_insight::record(pool, std::move(event));
  REQUIRE(recorded.has_value());
  const auto stored = co_await row<Stored>(
      pool, "SELECT run_id, instance_id, session_id, message_id, stage, status, payload, "
            "generation_id FROM engine.character_insights_events");
  CHECK(stored == Stored{run_id, b1, d1, std::nullopt, "structuring", "parse_error",
                         std::optional<Value>(payload), std::nullopt});
}

} // namespace

TEST_CASE("repo_character_insight::apply_extraction", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, applies(database.url()));
}

TEST_CASE("repo_character_insight::record", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, records(database.url()));
}

TEST_CASE("repo_character_insight::load", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, loads(database.url()));
}
