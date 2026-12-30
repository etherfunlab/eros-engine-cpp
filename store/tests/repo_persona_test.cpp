// SPDX-License-Identifier: MIT
#include "eros/store/repo/persona.hpp"

#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/migrate.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
using eros::core::PersonaGenome;
using eros::core::Value;
using eros::store::Pool;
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

eros::core::Uuid id(std::string_view text) {
  return eros::core::Uuid::parse(text).value_or(eros::core::Uuid{});
}

// A genome with a preset possession and wardrobe; its instance `...b1` owned by `...c1`, with item
// rows (one name twice, once a gift) and 21 clothing names; and a BYOC instance `...b2` with a key
// and one item.
constexpr std::string_view SEED = R"(
INSERT INTO engine.persona_genomes (id, name, system_prompt, tip_personality, art_metadata)
VALUES ('00000000-0000-0000-0000-0000000000a1', 'Aria', 'prompt', 'warm',
        '{"possessions": ["guitar", "lamp"], "wardrobe": ["scarf"], "age": 27}');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid) VALUES
  ('00000000-0000-0000-0000-0000000000b1', '00000000-0000-0000-0000-0000000000a1',
   '00000000-0000-0000-0000-0000000000c1');
INSERT INTO engine.persona_instances (id, owner_uid, byoc_key) VALUES
  ('00000000-0000-0000-0000-0000000000b2', '00000000-0000-0000-0000-0000000000c1',
   decode(repeat('ab', 32), 'hex'));
INSERT INTO engine.persona_instance_items (instance_id, kind, name, source, created_at) VALUES
  ('00000000-0000-0000-0000-0000000000b1', 'item', 'lamp', 'gift', '2026-12-01T00:00:01Z'),
  ('00000000-0000-0000-0000-0000000000b1', 'item', 'book', 'caller', '2026-12-01T00:00:02Z'),
  ('00000000-0000-0000-0000-0000000000b1', 'item', 'book', 'gift', '2026-12-01T00:00:03Z'),
  ('00000000-0000-0000-0000-0000000000b1', 'item', 'pen', 'caller', '2026-12-01T00:00:04Z'),
  ('00000000-0000-0000-0000-0000000000b2', 'clothing', 'hat', 'caller', '2026-12-01T00:00:05Z');
INSERT INTO engine.persona_instance_items (instance_id, kind, name, source, created_at)
SELECT '00000000-0000-0000-0000-0000000000b1', 'clothing', 'c' || lpad(n::text, 2, '0'),
       'caller', '2026-12-02T00:00:00Z'::timestamptz + n * interval '1 second'
FROM generate_series(1, 21) AS g(n);
)";

// Runs `sql` as a script on a connection from `pool`.
asio::awaitable<void> run_script(Pool pool, std::string sql) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = (co_await pool.acquire()).value();
  const auto done = co_await eros::store::execute_script(*connection, std::move(sql));
  INFO((done ? std::string() : to_string(done.error())));
  REQUIRE(done.has_value());
}

asio::awaitable<Pool> seeded_pool(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  auto pool = (co_await eros::store::build(executor, std::move(url))).value();
  const auto migrated = co_await eros::store::migrate(pool);
  REQUIRE(migrated.has_value());
  co_await run_script(pool, std::string(SEED));
  co_return pool;
}

// Assertions never hold a `co_await`: GCC 14 keeps the awaited result of an assertion's operand
// past its lifetime. Each result is awaited into a local first.

asio::awaitable<void> gates_and_instances(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url));
  const auto genome = id("00000000-0000-0000-0000-0000000000a1");
  const auto owner = id("00000000-0000-0000-0000-0000000000c1");
  const auto other_owner = id("00000000-0000-0000-0000-0000000000c2");
  const auto instance = id("00000000-0000-0000-0000-0000000000b1");

  const auto gate = (co_await repo::get_genome_gate(pool, genome)).value();
  CHECK(gate == repo::GenomeGate{.name = "Aria"});
  const auto no_gate = (co_await repo::get_genome_gate(pool, instance)).value();
  CHECK(no_gate == std::nullopt);

  const auto active = (co_await repo::find_active_instance(pool, genome, owner)).value();
  CHECK(active == instance);
  const auto none = (co_await repo::find_active_instance(pool, genome, other_owner)).value();
  CHECK(none == std::nullopt);
  const auto created = (co_await repo::ensure_active_instance(pool, genome, other_owner)).value();
  CHECK(created != instance);
  const auto found = (co_await repo::find_active_instance(pool, genome, other_owner)).value();
  CHECK(found == created);

  co_await run_script(pool, "UPDATE engine.persona_instances SET status = 'archived' WHERE id = "
                            "'00000000-0000-0000-0000-0000000000b1'");
  const auto archived = (co_await repo::find_active_instance(pool, genome, owner)).value();
  CHECK(archived == std::nullopt);
  const auto no_companion = (co_await repo::load_companion(pool, instance)).value();
  CHECK(no_companion == std::nullopt);
  const auto reactivated = (co_await repo::ensure_active_instance(pool, genome, owner)).value();
  CHECK(reactivated == instance);
  const auto active_again = (co_await repo::find_active_instance(pool, genome, owner)).value();
  CHECK(active_again == instance);
}

asio::awaitable<void> companions(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url));
  using eros::core::CompanionPersona;
  using eros::core::ItemKind;
  using eros::core::PersonaItem;
  const auto genome = id("00000000-0000-0000-0000-0000000000a1");
  const auto owner = id("00000000-0000-0000-0000-0000000000c1");
  const auto instance = id("00000000-0000-0000-0000-0000000000b1");
  const auto byoc_instance = id("00000000-0000-0000-0000-0000000000b2");

  const auto loaded = (co_await repo::load_companion(pool, instance)).value();
  REQUIRE(loaded.has_value());
  const CompanionPersona companion = loaded.value_or(CompanionPersona{});
  CHECK(companion.instance_id == instance);
  CHECK(companion.genome.id == genome);
  CHECK(companion.genome.name == "Aria");
  CHECK(companion.genome.system_prompt == "prompt");
  CHECK(companion.genome.tip_personality == "warm");
  CHECK(companion.genome.art_metadata ==
        Value{{"possessions", {"guitar", "lamp"}}, {"wardrobe", {"scarf"}}, {"age", 27}});
  CHECK(companion.instance.id == instance);
  CHECK(companion.instance.genome_id == genome);
  CHECK(companion.instance.owner_uid == owner);
  CHECK(companion.instance.status == "active");
  // The presets first, a gifted one marked; then the instance's own names by kind, newest first,
  // at most 20 per kind.
  std::vector<PersonaItem> items{
      {.kind = ItemKind::Item, .name = "guitar", .gifted = false},
      {.kind = ItemKind::Item, .name = "lamp", .gifted = true},
      {.kind = ItemKind::Clothing, .name = "scarf", .gifted = false},
  };
  for (int n = 21; n >= 2; --n) {
    items.push_back(
        {.kind = ItemKind::Clothing, .name = std::format("c{:02}", n), .gifted = false});
  }
  items.push_back({.kind = ItemKind::Item, .name = "pen", .gifted = false});
  items.push_back({.kind = ItemKind::Item, .name = "book", .gifted = true});
  CHECK(companion.items == items);

  const auto byoc_companion = (co_await repo::load_companion(pool, byoc_instance)).value();
  CHECK(byoc_companion == std::nullopt);
  const auto unknown = (co_await repo::load_companion(pool, genome)).value();
  CHECK(unknown == std::nullopt);

  const auto byoc = (co_await repo::load_byoc_instance(pool, byoc_instance)).value();
  CHECK(byoc == repo::ByocInstance{
                    .instance_id = byoc_instance,
                    .owner_uid = owner,
                    .key = std::vector<std::uint8_t>(32, 0xab),
                    .items = {{.kind = ItemKind::Clothing, .name = "hat", .gifted = false}},
                });
  const auto genome_instance = (co_await repo::load_byoc_instance(pool, instance)).value();
  CHECK(genome_instance == std::nullopt);
  co_await run_script(pool, "UPDATE engine.persona_instances SET status = 'archived' WHERE id = "
                            "'00000000-0000-0000-0000-0000000000b2'");
  const auto archived = (co_await repo::load_byoc_instance(pool, byoc_instance)).value();
  CHECK(archived == std::nullopt);
}

asio::awaitable<void> instance_gates(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url));
  const auto genome = id("00000000-0000-0000-0000-0000000000a1");
  const auto owner = id("00000000-0000-0000-0000-0000000000c1");
  const auto instance = id("00000000-0000-0000-0000-0000000000b1");
  const auto byoc_instance = id("00000000-0000-0000-0000-0000000000b2");

  const auto gate = (co_await repo::load_instance_gate(pool, instance)).value();
  CHECK(gate == repo::InstanceGate{.instance_id = instance,
                                   .genome_id = genome,
                                   .owner_uid = owner,
                                   .genome_name = "Aria"});
  // A BYOC instance has no genome.
  const auto byoc = (co_await repo::load_instance_gate(pool, byoc_instance)).value();
  CHECK(byoc == repo::InstanceGate{.instance_id = byoc_instance,
                                   .genome_id = std::nullopt,
                                   .owner_uid = owner,
                                   .genome_name = std::nullopt});
  const auto unknown = (co_await repo::load_instance_gate(pool, genome)).value();
  CHECK(unknown == std::nullopt);
  co_await run_script(pool, "UPDATE engine.persona_instances SET status = 'archived' WHERE id = "
                            "'00000000-0000-0000-0000-0000000000b1'");
  const auto archived = (co_await repo::load_instance_gate(pool, instance)).value();
  CHECK(archived == std::nullopt);
}

asio::awaitable<void> genome_writes(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url));
  const auto genome = id("00000000-0000-0000-0000-0000000000a1");
  const auto chosen = id("00000000-0000-0000-0000-0000000000a2");
  const repo::NewGenome card{
      .name = "Kenji",
      .system_prompt = "k",
      .tip_personality = std::nullopt,
      .art_metadata = Value{{"age", 30}},
  };

  const auto created = (co_await repo::create_genome(pool, chosen, card)).value();
  CHECK(created == repo::UpsertedGenome{.id = chosen, .created = true});
  // An id that exists is left as it is.
  const auto existing = (co_await repo::create_genome(pool, genome, card)).value();
  CHECK(existing == repo::UpsertedGenome{.id = genome, .created = false});
  const auto kept = (co_await repo::get_genome(pool, genome)).value();
  REQUIRE(kept.has_value());
  CHECK(kept.value_or(PersonaGenome{}).name == "Aria");
  const auto minted = (co_await repo::create_genome(pool, std::nullopt, card)).value();
  CHECK(minted.created);
  CHECK(minted.id != chosen);

  const auto updated = (co_await repo::update_genome(pool, genome, card)).value();
  CHECK(updated);
  const auto loaded = (co_await repo::get_genome(pool, genome)).value();
  REQUIRE(loaded.has_value());
  const PersonaGenome row = loaded.value_or(PersonaGenome{});
  CHECK(row.id == genome);
  CHECK(row.name == "Kenji");
  CHECK(row.system_prompt == "k");
  CHECK(row.tip_personality == std::nullopt);
  CHECK(row.art_metadata == Value{{"age", 30}});
  const auto unknown = id("00000000-0000-0000-0000-0000000000a9");
  const auto missing = (co_await repo::update_genome(pool, unknown, card)).value();
  CHECK_FALSE(missing);
  const auto none = (co_await repo::get_genome(pool, unknown)).value();
  CHECK_FALSE(none.has_value());
}

asio::awaitable<void> instances(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url));
  const auto genome = id("00000000-0000-0000-0000-0000000000a1");
  const auto owner = id("00000000-0000-0000-0000-0000000000c1");
  const auto other_owner = id("00000000-0000-0000-0000-0000000000c2");
  const auto byoc_instance = id("00000000-0000-0000-0000-0000000000b2");

  const auto created = (co_await repo::create_instance(pool, genome, other_owner)).value();
  const auto found = (co_await repo::find_active_instance(pool, genome, other_owner)).value();
  CHECK(found == created);
  const auto duplicate = co_await repo::create_instance(pool, genome, other_owner);
  REQUIRE_FALSE(duplicate.has_value());
  CHECK(duplicate.error().kind == eros::store::ErrorKind::Database);

  // An archived instance still has its owner; the key it holds sets it back to active.
  co_await run_script(pool, "UPDATE engine.persona_instances SET status = 'archived'");
  const auto archived_owner = (co_await repo::instance_owner(pool, byoc_instance)).value();
  CHECK(archived_owner == owner);
  const auto nobody = (co_await repo::instance_owner(pool, genome)).value();
  CHECK_FALSE(nobody.has_value());
  std::array<std::uint8_t, 32> key{};
  key.fill(0xab);
  const auto reactivated = (co_await repo::create_byoc_instance(pool, owner, key)).value();
  CHECK(reactivated == byoc_instance);
  const auto active = (co_await repo::load_byoc_instance(pool, byoc_instance)).value();
  CHECK(active.has_value());
  key.fill(0xcd);
  const auto another = (co_await repo::create_byoc_instance(pool, owner, key)).value();
  CHECK(another != byoc_instance);
  const auto loaded = (co_await repo::load_byoc_instance(pool, another)).value();
  CHECK(loaded == repo::ByocInstance{.instance_id = another,
                                     .owner_uid = owner,
                                     .key = std::vector<std::uint8_t>(32, 0xcd),
                                     .items = {}});
}

asio::awaitable<void> items(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url));
  const auto instance = id("00000000-0000-0000-0000-0000000000b1");
  const auto byoc_instance = id("00000000-0000-0000-0000-0000000000b2");

  // Every row, uncapped, newest first.
  const auto rows = (co_await repo::list_items(pool, instance)).value();
  REQUIRE(rows.size() == 25);
  CHECK(rows.front().name == "c21");
  CHECK(rows.front().kind == "clothing");
  CHECK(rows.back().name == "lamp");
  CHECK(rows.back().source == "gift");
  CHECK(rows.back().created_at ==
        eros::core::parse_rfc3339("2026-12-01T00:00:01Z").value_or(eros::core::Timestamp{}));

  const auto inserted =
      (co_await repo::insert_item(pool, byoc_instance, eros::core::ItemKind::Item, "围巾")).value();
  CHECK(inserted.kind == "item");
  CHECK(inserted.name == "围巾");
  CHECK(inserted.source == "caller");
  CHECK(inserted.user_message_id == std::nullopt);
  const auto listed = (co_await repo::list_items(pool, byoc_instance)).value();
  REQUIRE(listed.size() == 2);
  CHECK(std::ranges::contains(listed, inserted));

  // Only through its own instance.
  const auto elsewhere = (co_await repo::delete_item(pool, instance, inserted.id)).value();
  CHECK_FALSE(elsewhere);
  const auto deleted = (co_await repo::delete_item(pool, byoc_instance, inserted.id)).value();
  CHECK(deleted);
  const auto again = (co_await repo::delete_item(pool, byoc_instance, inserted.id)).value();
  CHECK_FALSE(again);
  const auto left = (co_await repo::list_items(pool, byoc_instance)).value();
  CHECK(left.size() == 1);
}

} // namespace

TEST_CASE("repo_persona::create_update_and_get_genome", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, genome_writes(database.url()));
}

TEST_CASE("repo_persona::create_instance_and_byoc_instance", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, instances(database.url()));
}

TEST_CASE("repo_persona::items", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, items(database.url()));
}

TEST_CASE("repo_persona::load_instance_gate_returns_fields_and_filters_active", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, instance_gates(database.url()));
}

TEST_CASE("repo_persona::upsert_genome_inserts_then_refreshes_in_place", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, upserts_by_name(database.url()));
}

TEST_CASE("repo_persona::genome_gate_and_active_instances", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, gates_and_instances(database.url()));
}

TEST_CASE("repo_persona::load_companion_and_byoc_instance", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, companions(database.url()));
}
