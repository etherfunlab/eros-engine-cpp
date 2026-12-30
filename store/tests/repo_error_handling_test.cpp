// SPDX-License-Identifier: MIT
#include "eros/store/repo/error_handling.hpp"

#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <set>
#include <string>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace error_handling = eros::store::repo::error_handling;
using eros::store::Pool;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

asio::awaitable<std::optional<std::string>> pick(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto picked = co_await error_handling::pick_chat_stream_fallback_phrase(pool);
  REQUIRE(picked.has_value());
  co_return std::move(*picked);
}

constexpr std::string_view SET_PAYLOAD =
    "INSERT INTO engine.error_handling_config (kind, payload) VALUES "
    "('chat_stream_failure_fallback_phrases', '{}') ON CONFLICT (kind) DO UPDATE SET payload = "
    "EXCLUDED.payload;"
    "UPDATE engine.error_handling_config SET payload = ";

asio::awaitable<void> picks(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  // The migrations seed the row.
  const auto seeded = co_await pick(pool);
  CHECK(seeded.has_value());
  co_await run_script(pool, "DELETE FROM engine.error_handling_config");
  const auto missing = co_await pick(pool);
  CHECK(missing == std::nullopt);

  for (const char* payload : {"'{\"a\": 1}'", "'[]'", "'[1]'", "'\"x\"'"}) {
    co_await run_script(pool, std::string(SET_PAYLOAD) + payload);
    const auto none = co_await pick(pool);
    CHECK(none == std::nullopt);
  }

  co_await run_script(pool, std::string(SET_PAYLOAD) + "'[\"only\"]'");
  const auto only = co_await pick(pool);
  CHECK(only == std::optional<std::string>("only"));

  co_await run_script(pool, std::string(SET_PAYLOAD) + R"('["a", "b", 3]')");
  std::set<std::optional<std::string>> seen;
  for (int i = 0; i < 200; ++i) {
    seen.insert(co_await pick(pool));
  }
  CHECK(seen == std::set<std::optional<std::string>>{std::nullopt, "a", "b"});
}

} // namespace

TEST_CASE("repo_error_handling::pick_chat_stream_fallback_phrase", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, picks(database.url()));
}
