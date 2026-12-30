// SPDX-License-Identifier: MIT
#include "eros/store/repo/scene.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace scene = eros::store::repo::scene;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::id;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

// What `operation` answers; its error fails the test.
template <class T>
asio::awaitable<T> ok(asio::awaitable<std::expected<T, eros::store::Error>> operation) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto answer = co_await std::move(operation);
  if (!answer) {
    FAIL(eros::store::to_string(answer.error()));
  }
  co_return std::move(*answer);
}

constexpr std::string_view SEEDS = R"(
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000d1', 'user', 'hi',
   '2026-12-01T12:00:00Z'),
  ('00000000-0000-0000-0000-0000000000f2', '00000000-0000-0000-0000-0000000000d1', 'user', 'yes',
   '2026-12-01T12:01:00Z'),
  ('00000000-0000-0000-0000-0000000000f3', '00000000-0000-0000-0000-0000000000d1', 'user', 'so',
   '2026-12-01T12:10:00Z');
INSERT INTO engine.llm_generations (generation_id, task) VALUES ('gen-1', 'seed');
)";

using Stored = std::tuple<Uuid, std::optional<Uuid>, std::optional<Uuid>, std::string, std::string,
                          std::optional<std::string>, std::optional<Value>,
                          std::optional<std::string>, std::optional<Value>, std::optional<Value>>;

// A secretary row of session `...d1` answering `message`.
scene::SceneEventInsert secretary(std::optional<Uuid> message, std::string place) {
  return {
      .instance_id = id("00000000-0000-0000-0000-0000000000b1"),
      .session_id = id("00000000-0000-0000-0000-0000000000d1"),
      .message_id = message,
      .role = std::string(scene::ROLE_SECRETARY),
      .status = "ok",
      .scene = std::move(place),
      .payload = Value::object(),
  };
}

asio::awaitable<std::int64_t> events(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.chat_scene_events");
}

// The place of instance `...b1`, or `none`.
asio::awaitable<std::string> place(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await scalar<std::string>(
      pool, "SELECT COALESCE((SELECT place FROM engine.chat_scene_state), 'none')");
}

asio::awaitable<void> records(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(SEEDS));
  const Uuid instance = id("00000000-0000-0000-0000-0000000000b1");
  const Uuid session = id("00000000-0000-0000-0000-0000000000d1");
  const Uuid message = id("00000000-0000-0000-0000-0000000000f1");
  const Value payload{{"now", "在地铁上"}, {"after", "在家"}, {"used", "now"}};
  const Value attempts = Value::array({Value{{"model", "a"}, {"error", "timeout"}}});
  const Value gateway = Value::array({Value{{"code", 502}}});
  const Uuid full =
      co_await ok(scene::record(pool, scene::SceneEventInsert{
                                          .instance_id = instance,
                                          .session_id = session,
                                          .message_id = message,
                                          .role = std::string(scene::ROLE_DIRECTOR),
                                          .status = "ok",
                                          .scene = "在地铁上",
                                          .payload = payload,
                                          .generation_id = "gen-1",
                                          .llm_attempts = std::optional<Value>(attempts),
                                          .gateway_errors = std::optional<Value>(gateway),
                                      }));
  const auto stored = co_await row<Stored>(
      pool, "SELECT instance_id, session_id, message_id, role, status, scene, payload, "
            "generation_id, llm_attempts, gateway_errors FROM engine.chat_scene_events WHERE id = "
            "'" +
                full.to_string() + "'");
  CHECK(stored == Stored{instance, session, message, "director", "ok", "在地铁上",
                         std::optional<Value>(payload), "gen-1", std::optional<Value>(attempts),
                         std::optional<Value>(gateway)});
}

asio::awaitable<void> records_if_live(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(SEEDS));
  const Uuid session = id("00000000-0000-0000-0000-0000000000d1");
  const Uuid first = id("00000000-0000-0000-0000-0000000000f1");
  const Uuid second = id("00000000-0000-0000-0000-0000000000f2");

  // Without a place the state is left alone.
  const auto alone =
      co_await ok(scene::record_if_live(pool, session, secretary(first, "山顶"), std::nullopt));
  CHECK(alone.has_value());
  const auto unwritten = co_await place(pool);
  CHECK(unwritten == "none");

  // With one, the state is stamped by the row's message.
  const auto with_place =
      co_await ok(scene::record_if_live(pool, session, secretary(second, "在家"), "在家"));
  CHECK(with_place.has_value());
  const auto written = co_await place(pool);
  CHECK(written == "在家");
  const bool stamped = co_await scalar<bool>(
      pool, "SELECT place_turn_at = '2026-12-01T12:01:00Z' FROM engine.chat_scene_state");
  CHECK(stamped);

  // A late secretary keeps its row and not the place.
  const auto late =
      co_await ok(scene::record_if_live(pool, session, secretary(first, "在公司"), "在公司"));
  CHECK(late.has_value());
  const auto kept = co_await place(pool);
  CHECK(kept == "在家");
  const auto three = co_await events(pool);
  CHECK(three == 3);

  // The row that fails takes the place with it.
  auto bad = secretary(second, "在阳台");
  bad.role = "other";
  const auto failed = co_await scene::record_if_live(pool, session, std::move(bad), "在阳台");
  CHECK_FALSE(failed.has_value());

  co_await run_script(pool, "UPDATE engine.chat_sessions SET archived = true WHERE id = "
                            "'00000000-0000-0000-0000-0000000000d1'");
  const auto archived =
      co_await ok(scene::record_if_live(pool, session, secretary(second, "在阳台"), "在阳台"));
  CHECK(archived == std::nullopt);
  const auto unknown = co_await ok(scene::record_if_live(
      pool, id("00000000-0000-0000-0000-0000000000d9"), secretary(second, "在阳台"), "在阳台"));
  CHECK(unknown == std::nullopt);
  const auto same = co_await events(pool);
  CHECK(same == 3);
  const auto unchanged = co_await place(pool);
  CHECK(unchanged == "在家");
}

} // namespace

TEST_CASE("repo_scene::record_writes_every_column", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, records(database.url()));
}

TEST_CASE("repo_scene::record_if_live", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, records_if_live(database.url()));
}
