// SPDX-License-Identifier: MIT
#include "eros/store/repo/scan_event.hpp"

#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "support/await.hpp"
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
#include <vector>

namespace {

namespace asio = boost::asio;
namespace scan_event = eros::store::repo::scan_event;
using eros::core::Uuid;
using eros::store::ErrorKind;
using eros::store::Pool;
using eros::store::testing::id;
using eros::store::testing::ok;
using eros::store::testing::run;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

using Row =
    std::tuple<std::optional<Uuid>, std::string, std::string, std::optional<std::string>, bool,
               std::int32_t, std::int32_t, bool, std::int32_t, std::optional<std::string>>;

asio::awaitable<std::vector<Row>> rows(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await ok(pool.acquire());
  co_return co_await ok(eros::store::query_as<Row>(
                            "SELECT instance_id, kind, status, model, served_fallback, "
                            "rows_covered, memories_written, episode_written, journal_written, "
                            "generation_id FROM engine.relationship_scan_events ORDER BY id")
                            .fetch_all(*connection));
}

asio::awaitable<void> records(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const Uuid instance = id("00000000-0000-0000-0000-0000000000b1");

  co_await ok(scan_event::record(pool, scan_event::ScanEventInsert{
                                           .instance_id = instance,
                                           .kind = "scan",
                                           .status = "ok",
                                           .model = "scan/f",
                                           .served_fallback = true,
                                           .rows_covered = 12,
                                           .memories_written = 2,
                                           .episode_written = true,
                                           .journal_written = 1,
                                           .generation_id = "gen-1",
                                       }));
  co_await ok(scan_event::record(pool, scan_event::ScanEventInsert{
                                           .instance_id = instance,
                                           .kind = "arc",
                                           .status = "rejected",
                                       }));
  const std::vector<Row> expected{
      Row{instance, "scan", "ok", "scan/f", true, 12, 2, true, 1, "gen-1"},
      Row{instance, "arc", "rejected", std::nullopt, false, 0, 0, false, 0, std::nullopt},
  };
  const auto written = co_await rows(pool);
  CHECK(written == expected);

  // The table refuses a status outside its vocabulary and an instance that does not exist.
  const auto unknown_status = co_await scan_event::record(pool, scan_event::ScanEventInsert{
                                                                    .instance_id = instance,
                                                                    .kind = "scan",
                                                                    .status = "exploded",
                                                                });
  REQUIRE_FALSE(unknown_status.has_value());
  CHECK(unknown_status.error().kind == ErrorKind::Database);
  const auto no_instance = co_await scan_event::record(
      pool, scan_event::ScanEventInsert{
                .instance_id = id("00000000-0000-0000-0000-0000000000ff"),
                .kind = "scan",
                .status = "ok",
            });
  CHECK_FALSE(no_instance.has_value());
  const auto unchanged = co_await rows(pool);
  CHECK(unchanged == expected);
}

} // namespace

TEST_CASE("repo_scan_event::record", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, records(database.url()));
}
