// SPDX-License-Identifier: MIT
#include "eros/store/repo/generation.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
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

namespace {

namespace asio = boost::asio;
namespace generation = eros::store::repo::generation;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::id;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

using Stored = std::tuple<std::optional<Uuid>, std::string, std::optional<std::string>,
                          std::optional<std::string>, std::optional<Value>>;

asio::awaitable<void> records(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const Uuid session = id("00000000-0000-0000-0000-0000000000d1");
  const Value usage{{"prompt_tokens", 12}, {"cost", 0.25}};
  const auto first = co_await generation::record(pool, generation::LlmGenerationInsert{
                                                           .generation_id = "gen-1",
                                                           .session_id = session,
                                                           .task = "affinity_evaluation",
                                                           .model = "m/one",
                                                           .served_model = "m/one-served",
                                                           .usage = std::optional<Value>(usage),
                                                       });
  REQUIRE(first.has_value());
  // The first write wins.
  const auto again = co_await generation::record(pool, generation::LlmGenerationInsert{
                                                           .generation_id = "gen-1",
                                                           .session_id = std::nullopt,
                                                           .task = "other",
                                                           .model = std::nullopt,
                                                           .served_model = std::nullopt,
                                                           .usage = std::nullopt,
                                                       });
  REQUIRE(again.has_value());
  const auto bare = co_await generation::record(pool, generation::LlmGenerationInsert{
                                                          .generation_id = "gen-2",
                                                          .session_id = std::nullopt,
                                                          .task = "world_director",
                                                          .model = std::nullopt,
                                                          .served_model = std::nullopt,
                                                          .usage = std::nullopt,
                                                      });
  REQUIRE(bare.has_value());

  const auto count =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.llm_generations");
  CHECK(count == 2);
  const auto one = co_await row<Stored>(
      pool, "SELECT session_id, task, model, served_model, usage FROM engine.llm_generations "
            "WHERE generation_id = 'gen-1'");
  CHECK(one == Stored{session, "affinity_evaluation", "m/one", "m/one-served",
                      std::optional<Value>(usage)});
  const auto two = co_await row<Stored>(
      pool, "SELECT session_id, task, model, served_model, usage FROM engine.llm_generations "
            "WHERE generation_id = 'gen-2'");
  CHECK(two == Stored{std::nullopt, "world_director", std::nullopt, std::nullopt, std::nullopt});
  const auto usage_text = co_await scalar<std::string>(
      pool, "SELECT usage::text FROM engine.llm_generations WHERE generation_id = 'gen-1'");
  CHECK(usage_text == R"({"cost": 0.25, "prompt_tokens": 12})");
}

} // namespace

TEST_CASE("repo_generation::record_is_idempotent", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, records(database.url()));
}
