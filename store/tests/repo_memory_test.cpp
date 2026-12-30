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
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace memory = eros::store::repo::memory;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::at;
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

std::vector<std::string> contents(const std::vector<memory::ProfileMemoryChange>& rows) {
  std::vector<std::string> out;
  out.reserve(rows.size());
  for (const auto& r : rows) {
    out.push_back(r.content);
  }
  return out;
}

// User `c1`'s extracted profile rows `m1` to `m3`, `m2` and `m3` of one instant; `m4` of user
// `c2`; a raw profile row `m5` and a relationship row `m6`.
constexpr std::string_view ROWS = R"(
INSERT INTO engine.companion_memories
  (id, user_id, session_id, instance_id, content, embedding, category, metadata, created_at)
SELECT ('00000000-0000-0000-0000-0000000000f' || n)::uuid,
       ('00000000-0000-0000-0000-0000000000c' || CASE WHEN n = 4 THEN 2 ELSE 1 END)::uuid,
       '00000000-0000-0000-0000-0000000000d1',
       CASE WHEN n = 6 THEN '00000000-0000-0000-0000-0000000000b1'::uuid END,
       'm' || n, array_fill(0::real, ARRAY[512])::vector(512),
       CASE WHEN n <> 5 THEN 'fact' END, CASE WHEN n = 1 THEN '{"domain": "work"}'::jsonb END,
       '2026-12-01T00:00:00Z'::timestamptz + (n - CASE WHEN n = 3 THEN 1 ELSE 0 END) * interval
         '1 hour'
FROM generate_series(1, 6) AS g(n);
)";

asio::awaitable<void> profile_rows(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));
  const Uuid c1 = id("00000000-0000-0000-0000-0000000000c1");
  const Uuid c2 = id("00000000-0000-0000-0000-0000000000c2");
  const Uuid m1 = id("00000000-0000-0000-0000-0000000000f1");
  const Uuid m2 = id("00000000-0000-0000-0000-0000000000f2");

  const auto changes = co_await memory::list_profile_changes(pool, {}, {}, 2);
  REQUIRE(changes.has_value());
  CHECK(contents(*changes) == std::vector<std::string>{"m1", "m2"});
  const Value work{{"domain", "work"}};
  const memory::ProfileMemoryChange first{
      .id = m1,
      .user_id = c1,
      .content = "m1",
      .category = "fact",
      .metadata = std::optional<Value>(work),
      .created_at = at("2026-12-01T01:00:00Z"),
  };
  CHECK(changes->front() == first);
  const auto later =
      co_await memory::list_profile_changes(pool, changes->back().created_at, m2, 10);
  REQUIRE(later.has_value());
  CHECK(contents(*later) == std::vector<std::string>{"m3", "m4"});

  const auto owned = co_await memory::list_profile_owned(pool, c1, std::nullopt, 1);
  REQUIRE(owned.has_value());
  CHECK(contents(*owned) == std::vector<std::string>{"m3"});
  const auto cursor = std::pair{owned->back().created_at, owned->back().id};
  const auto older = co_await memory::list_profile_owned(pool, c1, cursor, 10);
  REQUIRE(older.has_value());
  CHECK(contents(*older) == std::vector<std::string>{"m2", "m1"});

  // Another user's row, the raw row and the relationship row are not deletable.
  const auto other = co_await memory::delete_profile_owned(pool, c2, m1);
  REQUIRE(other.has_value());
  CHECK_FALSE(*other);
  for (const std::string_view kept :
       {"00000000-0000-0000-0000-0000000000f5", "00000000-0000-0000-0000-0000000000f6"}) {
    const auto refused = co_await memory::delete_profile_owned(pool, c1, id(kept));
    REQUIRE(refused.has_value());
    CHECK_FALSE(*refused);
  }
  const auto deleted = co_await memory::delete_profile_owned(pool, c1, m1);
  REQUIRE(deleted.has_value());
  CHECK(*deleted);
  using Tombstone = std::tuple<std::int64_t, std::string, Uuid>;
  const auto tombstones =
      co_await row<Tombstone>(pool, "SELECT count(*) OVER (), kind, id FROM engine.row_deletions");
  CHECK(tombstones == Tombstone{1, "memory", m1});
  const auto left =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.companion_memories");
  CHECK(left == 5);
  // The profile is not marked due.
  const auto states =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.human_profile_state");
  CHECK(states == 0);

  // `upsert` asks for no live session; the profile layer drops the instance.
  const auto upserted = co_await memory::upsert(pool, memory::MemoryLayer::Profile,
                                                id("00000000-0000-0000-0000-0000000000d1"), c1,
                                                id("00000000-0000-0000-0000-0000000000b1"), "m7",
                                                vec(1.0F), std::string("event"), std::nullopt);
  REQUIRE(upserted.has_value());
  const auto newest = co_await memory::list_profile_owned(pool, c1, std::nullopt, 1);
  REQUIRE(newest.has_value());
  REQUIRE(newest->size() == 1);
  CHECK(newest->front().id == *upserted);
}

} // namespace

TEST_CASE("repo_memory::profile_rows", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, profile_rows(database.url()));
}

TEST_CASE("repo_memory::upsert_if_live_and_search", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, memories(database.url()));
}
