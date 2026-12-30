// SPDX-License-Identifier: MIT
#include "eros/store/repo/arc.hpp"

#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "support/await.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace arc = eros::store::repo::arc;
using eros::core::Uuid;
using eros::store::ErrorKind;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::ok;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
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

// The scan state row that keeps `...b1`'s relationship live.
constexpr std::string_view LIVE = R"(
INSERT INTO engine.relationship_scan_state (instance_id, scanned_through_at, live_from_at)
VALUES ('00000000-0000-0000-0000-0000000000b1', now(), now());
)";

asio::awaitable<void> replaces(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(LIVE));
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  const auto t1 = at("2026-12-01T10:00:00Z");
  const auto t2 = at("2026-12-02T10:00:00Z");

  const auto no_opening =
      co_await arc::replace_if_live(pool, b1, std::nullopt, "arc one", t1, std::nullopt);
  REQUIRE_FALSE(no_opening.has_value());
  CHECK(no_opening.error().kind == ErrorKind::Protocol);
  CHECK(no_opening.error().message == "opening required on first arc");

  const bool first =
      co_await ok(arc::replace_if_live(pool, b1, "how it began", "arc one", t1, "gen-1"));
  CHECK(first);
  const auto one = co_await ok(arc::load(pool, b1));
  CHECK(must(one).opening == "how it began");
  CHECK(must(one).arc == "arc one");
  CHECK(must(one).previous_arc == std::nullopt);
  CHECK(must(one).folded_through == t1);

  // The stored opening is kept, given again or not.
  const bool second =
      co_await ok(arc::replace_if_live(pool, b1, "ignored", "arc two", t2, "gen-2"));
  CHECK(second);
  const auto two = co_await ok(arc::load(pool, b1));
  CHECK(must(two).opening == "how it began");
  CHECK(must(two).arc == "arc two");
  CHECK(must(two).previous_arc == "arc one");
  CHECK(must(two).folded_through == t2);
  const bool third =
      co_await ok(arc::replace_if_live(pool, b1, std::nullopt, "arc three", t2, std::nullopt));
  CHECK(third);
  const auto three = co_await ok(arc::load(pool, b1));
  CHECK(must(three).arc == "arc three");
  CHECK(must(three).previous_arc == "arc two");
  const auto generation = co_await scalar<std::optional<std::string>>(
      pool, "SELECT generation_id FROM engine.relationship_arcs");
  CHECK(generation == std::nullopt);

  // No state row, no write, and no opening asked for.
  co_await run_script(pool, "DELETE FROM engine.relationship_scan_state");
  const bool with_opening =
      co_await ok(arc::replace_if_live(pool, b1, "how it began", "arc four", t2, std::nullopt));
  CHECK_FALSE(with_opening);
  const bool without =
      co_await ok(arc::replace_if_live(pool, b1, std::nullopt, "arc four", t2, std::nullopt));
  CHECK_FALSE(without);
  const auto kept = co_await ok(arc::load(pool, b1));
  CHECK(kept == three);
}

asio::awaitable<void> commit_once_waited_on(Pool pool, eros::store::Connection* holder) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await eros::store::testing::wait_for_lock_wait(pool);
  co_await ok(eros::store::commit(*holder));
}

// A delete of the state row that has not committed holds the rewrite, which then writes nothing.
asio::awaitable<void> waits_for_a_delete(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(LIVE));
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  auto holder = co_await ok(pool.acquire());
  co_await ok(eros::store::begin(*holder));
  co_await ok(eros::store::execute_script(*holder, "DELETE FROM engine.relationship_scan_state"));

  using asio::experimental::awaitable_operators::operator&&;
  const auto written = co_await (arc::replace_if_live(pool, b1, "how it began", "arc",
                                                      at("2026-12-01T10:00:00Z"), std::nullopt) &&
                                 commit_once_waited_on(pool, &*holder));
  REQUIRE(written.has_value());
  CHECK_FALSE(*written);
  const auto none = co_await ok(arc::load(pool, b1));
  CHECK(none == std::nullopt);
}

} // namespace

TEST_CASE("repo_arc::load", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, loads(database.url()));
}

TEST_CASE("repo_arc::replace_if_live", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, replaces(database.url()));
}

TEST_CASE("repo_arc::replace_if_live_waits_for_a_delete", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, waits_for_a_delete(database.url()));
}
