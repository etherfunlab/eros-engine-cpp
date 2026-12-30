// SPDX-License-Identifier: MIT
#include "eros/store/repo/insight.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <tuple>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace insight = eros::store::repo::insight;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::id;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

using Stored = std::tuple<Uuid, Uuid, std::optional<Uuid>, std::optional<Uuid>, std::string,
                          std::string, std::optional<Value>, std::optional<std::string>>;

asio::awaitable<void> records(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(
      std::move(url), "INSERT INTO engine.llm_generations (generation_id, task) VALUES ('gen-1', "
                      "'insight_extraction');");
  const Uuid c1 = id("00000000-0000-0000-0000-0000000000c1");
  const Uuid d1 = id("00000000-0000-0000-0000-0000000000d1");
  const Uuid r1 = id("00000000-0000-0000-0000-0000000000e1");
  const Uuid r2 = id("00000000-0000-0000-0000-0000000000e2");
  const Value facts{{"facts", Value::array({"x"})}};
  insight::InsightEventInsert full{
      .run_id = r1,
      .user_id = c1,
      .session_id = d1,
      .message_id = std::nullopt,
      .stage = "facts",
      .status = "ok",
      .payload = std::optional<Value>(facts),
      .generation_id = "gen-1",
  };
  const auto recorded = co_await insight::record(pool, std::move(full));
  REQUIRE(recorded.has_value());
  insight::InsightEventInsert bare{
      .run_id = r2,
      .user_id = c1,
      .session_id = std::nullopt,
      .message_id = std::nullopt,
      .stage = "facts",
      .status = "parse_error",
      .payload = std::nullopt,
      .generation_id = std::nullopt,
  };
  const auto recorded_bare = co_await insight::record(pool, std::move(bare));
  REQUIRE(recorded_bare.has_value());

  const std::string sql = "SELECT run_id, user_id, session_id, message_id, stage, status, payload, "
                          "generation_id FROM engine.human_insights_events WHERE status = ";
  const auto ok = co_await row<Stored>(pool, sql + "'ok'");
  CHECK(ok ==
        Stored{r1, c1, d1, std::nullopt, "facts", "ok", std::optional<Value>(facts), "gen-1"});
  const auto failed = co_await row<Stored>(pool, sql + "'parse_error'");
  CHECK(failed == Stored{r2, c1, std::nullopt, std::nullopt, "facts", "parse_error", std::nullopt,
                         std::nullopt});
}

} // namespace

TEST_CASE("repo_insight::record", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, records(database.url()));
}
