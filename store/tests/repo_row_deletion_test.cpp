// SPDX-License-Identifier: MIT
#include "eros/store/repo/row_deletion.hpp"

#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace row_deletion = eros::store::repo::row_deletion;
using eros::core::Uuid;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

asio::awaitable<void> records(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const Uuid one = id("00000000-0000-0000-0000-000000000001");
  const Uuid two = id("00000000-0000-0000-0000-000000000002");
  const Uuid three = id("00000000-0000-0000-0000-000000000003");
  {
    auto connection = (co_await pool.acquire()).value();
    const auto begun = co_await eros::store::begin(*connection);
    REQUIRE(begun.has_value());
    const auto first =
        co_await row_deletion::insert_in_tx(*connection, row_deletion::KIND_MEMORY, one);
    REQUIRE(first.has_value());
    const std::vector<Uuid> facts{two, three};
    const auto rest =
        co_await row_deletion::insert_many_in_tx(*connection, row_deletion::KIND_FACT, facts);
    REQUIRE(rest.has_value());
    // Both write inside the caller's transaction.
    const auto outside =
        co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.row_deletions");
    CHECK(outside == 0);
    const auto committed = co_await eros::store::commit(*connection);
    REQUIRE(committed.has_value());
  }
  co_await run_script(pool,
                      "UPDATE engine.row_deletions SET deleted_at = '2026-12-01T00:00:00Z';"
                      "UPDATE engine.row_deletions SET deleted_at = '2026-12-02T00:00:00Z' WHERE "
                      "id = '00000000-0000-0000-0000-000000000001'");

  const auto page = co_await row_deletion::list_changes(pool, {}, {}, 2);
  REQUIRE(page.has_value());
  const std::vector<row_deletion::RowDeletion> first_two{
      {.kind = "fact", .id = two, .deleted_at = at("2026-12-01T00:00:00Z")},
      {.kind = "fact", .id = three, .deleted_at = at("2026-12-01T00:00:00Z")},
  };
  CHECK(*page == first_two);
  const auto next = co_await row_deletion::list_changes(pool, at("2026-12-01T00:00:00Z"), two, 10);
  REQUIRE(next.has_value());
  const std::vector<row_deletion::RowDeletion> after_two{
      {.kind = "fact", .id = three, .deleted_at = at("2026-12-01T00:00:00Z")},
      {.kind = "memory", .id = one, .deleted_at = at("2026-12-02T00:00:00Z")},
  };
  CHECK(*next == after_two);
}

} // namespace

TEST_CASE("repo_row_deletion::records_and_lists", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, records(database.url()));
}
