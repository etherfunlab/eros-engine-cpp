// SPDX-License-Identifier: MIT
#include "eros/store/repo/memory.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace memory = eros::store::repo::memory;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

constexpr std::size_t DIM = 512;

// The 512-dimensional vector `x` along axis 0 and `y` along `axis`.
std::vector<float> vec(float x, std::size_t axis = 1, float y = 0.0F) {
  std::vector<float> v(DIM, 0.0F);
  v[0] = x;
  v[axis] = y;
  return v;
}

asio::awaitable<std::optional<Uuid>> upsert(Pool pool, std::string_view live,
                                            memory::MemoryLayer layer, std::string content,
                                            std::vector<float> embedding,
                                            std::optional<std::string> category,
                                            std::optional<Value> metadata) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto written = co_await memory::upsert_if_live(
      pool, id(live), layer, id("00000000-0000-0000-0000-0000000000d1"),
      id("00000000-0000-0000-0000-0000000000c1"), id("00000000-0000-0000-0000-0000000000b1"),
      std::move(content), std::move(embedding), std::move(category), std::move(metadata));
  REQUIRE(written.has_value());
  co_return *written;
}

std::vector<std::string> contents(const std::vector<memory::MemoryRow>& rows) {
  std::vector<std::string> out;
  out.reserve(rows.size());
  for (const auto& r : rows) {
    out.push_back(r.content);
  }
  return out;
}

using Stored = std::tuple<std::optional<Uuid>, std::string, std::optional<std::string>,
                          std::optional<Value>, std::string>;

asio::awaitable<void> memories(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  constexpr std::string_view d1 = "00000000-0000-0000-0000-0000000000d1";
  const Uuid c1 = id("00000000-0000-0000-0000-0000000000c1");
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");

  const auto rel = co_await upsert(pool, d1, memory::MemoryLayer::Relationship, "用户：hi",
                                   vec(0.5F, 1, 0.25F), std::nullopt, std::nullopt);
  REQUIRE(rel.has_value());
  const Value meta{{"domain", "work"}, {"confidence", 0.8}};
  const auto prof = co_await upsert(pool, d1, memory::MemoryLayer::Profile, "works nights",
                                    vec(1.0F), std::string("fact"), std::optional<Value>(meta));
  REQUIRE(prof.has_value());

  const auto stored_rel = co_await row<Stored>(
      pool, "SELECT instance_id, content, category, metadata, embedding::text FROM "
            "engine.companion_memories WHERE id = '" +
                must(rel).to_string() + "'");
  std::string rel_vector = "[0.5,0.25";
  for (std::size_t i = 2; i < DIM; ++i) {
    rel_vector += ",0";
  }
  rel_vector += ']';
  CHECK(stored_rel == Stored{b1, "用户：hi", std::nullopt, std::nullopt, rel_vector});
  // The profile layer drops the instance.
  const auto stored_prof = co_await row<Stored>(
      pool, "SELECT instance_id, content, category, metadata, '' FROM engine.companion_memories "
            "WHERE id = '" +
                must(prof).to_string() + "'");
  CHECK(stored_prof ==
        Stored{std::nullopt, "works nights", "fact", std::optional<Value>(meta), ""});

  // An archived session writes nothing.
  co_await run_script(pool, "UPDATE engine.chat_sessions SET archived = true WHERE id = "
                            "'00000000-0000-0000-0000-0000000000d2'");
  const auto refused = co_await upsert(pool, "00000000-0000-0000-0000-0000000000d2",
                                       memory::MemoryLayer::Relationship, "x", vec(1.0F),
                                       std::nullopt, std::nullopt);
  CHECK(refused == std::nullopt);
  const auto count =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.companion_memories");
  CHECK(count == 2);

  // More rows for the searches: a legacy transcript row, two more profile categories.
  co_await upsert(pool, d1, memory::MemoryLayer::Relationship, "用户：old\nAI：reply",
                  vec(0.5F, 1, 0.25F), std::nullopt, std::nullopt);
  co_await upsert(pool, d1, memory::MemoryLayer::Relationship, "用户：far", vec(-1.0F),
                  std::nullopt, std::nullopt);
  co_await upsert(pool, d1, memory::MemoryLayer::Profile, "likes tea", vec(0.1F, 2, 1.0F),
                  std::string("fact"), std::nullopt);
  co_await upsert(pool, d1, memory::MemoryLayer::Profile, "fears dogs", vec(1.0F, 3, 0.1F),
                  std::string("emotion"), std::nullopt);
  co_await upsert(pool, d1, memory::MemoryLayer::Profile, "raw profile", vec(1.0F, 4, 0.5F),
                  std::nullopt, std::nullopt);

  const auto rel_hits = co_await memory::search(pool, c1, b1, vec(1.0F), 5);
  REQUIRE(rel_hits.has_value());
  CHECK(contents(*rel_hits) == std::vector<std::string>{"用户：hi", "用户：far"});
  REQUIRE_FALSE(rel_hits->empty());
  CHECK(rel_hits->front().id == must(rel));
  CHECK(rel_hits->front().instance_id == b1);

  const auto prof_hits = co_await memory::search(pool, c1, std::nullopt, vec(1.0F), 2);
  REQUIRE(prof_hits.has_value());
  REQUIRE(prof_hits->size() == 2);
  CHECK(prof_hits->at(1).content == "fears dogs");

  const auto grouped = co_await memory::search_profile_grouped(pool, c1, vec(1.0F), 1);
  REQUIRE(grouped.has_value());
  CHECK(contents(*grouped) == std::vector<std::string>{"fears dogs", "works nights"});
  REQUIRE(grouped->size() == 2);
  CHECK(grouped->at(1).metadata == std::optional<Value>(meta));
  const auto grouped_two = co_await memory::search_profile_grouped(pool, c1, vec(1.0F), 2);
  REQUIRE(grouped_two.has_value());
  CHECK(contents(*grouped_two) ==
        std::vector<std::string>{"fears dogs", "works nights", "likes tea"});
}

} // namespace

TEST_CASE("repo_memory::upsert_if_live_and_search", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, memories(database.url()));
}
