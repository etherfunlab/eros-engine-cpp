// SPDX-License-Identifier: MIT
// The snapshot sweeper on its schedule. The schedule itself is cron_test.cpp's.
#include "config/env.hpp"
#include "pipeline/snapshot.hpp"
#include "support/background.hpp"
#include "support/pipeline_test.hpp"
#include "support/repo_test.hpp"

#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {

using eros::server::config::Env;
using eros::server::testing::Bench;
using eros::server::testing::script;

Env on(std::string_view cron) {
  Env env;
  env.snapshot.cron = cron;
  return env;
}

} // namespace

TEST_CASE("snapshot::copies_every_profile_once_a_second", "[db]") {
  using namespace boost::asio::experimental::awaitable_operators;
  Bench bench(script({}), "",
              "INSERT INTO engine.human_insights (user_id, occupation) VALUES "
              "('00000000-0000-0000-0000-0000000000c1', '编辑'), "
              "('00000000-0000-0000-0000-0000000000c2', NULL);",
              on("* * * * * *"));
  const auto copied = [](eros::store::Pool pool) -> boost::asio::awaitable<void> {
    for (int i = 0; i < 1000; ++i) {
      const auto rows = co_await eros::store::testing::scalar<std::int64_t>(
          pool, "SELECT count(*) FROM engine.human_insights_snapshot");
      if (rows >= 6) {
        co_return;
      }
      co_await eros::store::testing::pause();
    }
    throw std::runtime_error("no snapshots");
  };
  bench.run([](boost::asio::awaitable<void> sweeper,
               boost::asio::awaitable<void> until) -> boost::asio::awaitable<void> {
    co_await (std::move(sweeper) || std::move(until));
  }(eros::server::pipeline::snapshot::sweeper(bench.state()), copied(bench.pool())));
  // Each second fires once, at its start.
  CHECK(bench.text("SELECT string_agg(DISTINCT n::text, ',') FROM (SELECT count(*) AS n FROM "
                   "engine.human_insights_snapshot GROUP BY date_trunc('second', captured_at), "
                   "user_id) t") == "1");
  CHECK(bench.text("SELECT (snapshot = to_jsonb(hi))::text FROM engine.human_insights_snapshot s "
                   "JOIN engine.human_insights hi USING (user_id) WHERE occupation = '编辑' LIMIT "
                   "1") == "true");
  CHECK(bench.logged().contains(" INFO eros_engine_cpp::pipeline::snapshot: snapshot sweeper "
                                "starting cron=* * * * * * tz=Asia/Singapore\n"));
  CHECK(bench.logged().contains("snapshot: fire complete written=2 fire_at="));
}

TEST_CASE("snapshot::a_schedule_it_cannot_follow_ends_the_sweeper", "[db]") {
  Bench bad(script({}), "", "", on("not a cron"));
  bad.run(eros::server::pipeline::snapshot::sweeper(bad.state()));
  CHECK(bad.logged().contains(
      "ERROR eros_engine_cpp::pipeline::snapshot: snapshot: invalid SNAPSHOT_CRON; sweeper "
      "disabled cron=not a cron error="));
  Bench past(script({}), "", "", on("0 0 0 1 1 * 2000"));
  past.run(eros::server::pipeline::snapshot::sweeper(past.state()));
  CHECK(past.logged().contains("snapshot cron yielded no upcoming fire; exiting\n"));
}
