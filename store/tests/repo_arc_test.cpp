// SPDX-License-Identifier: MIT
#include "eros/store/repo/arc.hpp"

#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace arc = eros::store::repo::arc;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::run;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

constexpr std::string_view ARC = R"(
INSERT INTO engine.relationship_arcs
  (instance_id, opening, arc, previous_arc, folded_through, generation_id, updated_at)
VALUES ('00000000-0000-0000-0000-0000000000b1', 'met', 'grew close', NULL,
        '2026-12-01T10:00:00.5Z', 'g', '2026-12-02T00:00:00Z');
)";

asio::awaitable<void> loads(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ARC));
  const auto loaded = co_await arc::load(pool, id("00000000-0000-0000-0000-0000000000b1"));
  REQUIRE(loaded.has_value());
  CHECK(*loaded == std::optional<arc::ArcRow>(arc::ArcRow{
                       .instance_id = id("00000000-0000-0000-0000-0000000000b1"),
                       .opening = "met",
                       .arc = "grew close",
                       .previous_arc = std::nullopt,
                       .folded_through = at("2026-12-01T10:00:00.5Z"),
                       .updated_at = at("2026-12-02T00:00:00Z"),
                   }));
  const auto none = co_await arc::load(pool, id("00000000-0000-0000-0000-0000000000b2"));
  REQUIRE(none.has_value());
  CHECK(*none == std::nullopt);
}

} // namespace

TEST_CASE("repo_arc::load", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, loads(database.url()));
}
