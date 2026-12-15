// SPDX-License-Identifier: MIT
#include "eros/store/repo/persona.hpp"

#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/migrate.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

namespace {

namespace asio = boost::asio;
using eros::core::PersonaGenome;
using eros::core::Value;
using eros::store::testing::run;
using eros::store::testing::TestDatabase;
namespace repo = eros::store::repo::persona;

using GenomeRow =
    std::tuple<eros::core::Uuid, std::string, std::string, std::optional<std::string>, Value>;

asio::awaitable<void> upserts_by_name(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  auto pool = (co_await eros::store::build(executor, std::move(url))).value();
  const auto migrated = co_await eros::store::migrate(pool);
  REQUIRE(migrated);
  auto connection = (co_await pool.acquire()).value();

  PersonaGenome genome{
      .id = std::nullopt,
      .name = "Aria",
      .system_prompt = "first",
      .tip_personality = "warm",
      .art_metadata = Value{{"age", 27}},
  };
  const auto created = (co_await repo::upsert_genome(*connection, genome)).value();
  CHECK(created.created);

  genome.system_prompt = "second";
  genome.tip_personality = std::nullopt;
  genome.art_metadata = Value{{"timezone", "America/Chicago"}};
  const auto refreshed = (co_await repo::upsert_genome(*connection, genome)).value();
  CHECK_FALSE(refreshed.created);
  CHECK(refreshed.id == created.id);

  const PersonaGenome kenji{
      .id = std::nullopt,
      .name = "Kenji",
      .system_prompt = "k",
      .tip_personality = std::nullopt,
      .art_metadata = Value{},
  };
  const auto other = (co_await repo::upsert_genome(*connection, kenji)).value();
  CHECK(other.created);
  CHECK(other.id != created.id);

  const auto row = (co_await eros::store::query_as<GenomeRow>(
                        "SELECT id, name, system_prompt, tip_personality, art_metadata "
                        "FROM engine.persona_genomes WHERE name = 'Aria'")
                        .fetch_one(*connection))
                       .value();
  CHECK(std::get<0>(row) == created.id);
  CHECK(std::get<2>(row) == "second");
  CHECK_FALSE(std::get<3>(row).has_value());
  CHECK(std::get<4>(row) == Value{{"timezone", "America/Chicago"}});
  const auto count = (co_await eros::store::query_scalar<std::int64_t>(
                          "SELECT count(*) FROM engine.persona_genomes")
                          .fetch_one(*connection))
                         .value();
  CHECK(count == 2);
}

} // namespace

TEST_CASE("repo_persona::upsert_genome_inserts_then_refreshes_in_place", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, upserts_by_name(database.url()));
}
