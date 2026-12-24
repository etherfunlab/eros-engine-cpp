// SPDX-License-Identifier: MIT
#include "eros/store/repo/chat_queue.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/migrate.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/chat.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

// Assertions never hold a `co_await`: GCC 14 keeps the awaited result of an assertion's operand
// past its lifetime. Each result is awaited into a local first.

namespace {

namespace asio = boost::asio;
namespace chat = eros::store::repo::chat;
namespace queue = eros::store::repo::chat_queue;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::run;
using eros::store::testing::TestDatabase;
using Outcome = queue::ClaimedEnqueueOutcome;

Uuid id(std::string_view text) { return Uuid::parse(text).value_or(Uuid{}); }

// User `...c1`'s session `...d1`, last active long ago, with a user row stored before stream turns
// rode the queue.
constexpr std::string_view SEED = R"(
INSERT INTO engine.persona_genomes (id, name, system_prompt)
VALUES ('00000000-0000-0000-0000-0000000000a1', 'Aria', 'p');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid) VALUES
  ('00000000-0000-0000-0000-0000000000b1', '00000000-0000-0000-0000-0000000000a1',
   '00000000-0000-0000-0000-0000000000c1');
INSERT INTO engine.chat_sessions (id, user_id, instance_id, last_active_at) VALUES
  ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', '2026-01-01T00:00:00Z');
INSERT INTO engine.chat_messages (id, session_id, role, content, client_msg_id) VALUES
  ('00000000-0000-0000-0000-000000000009', '00000000-0000-0000-0000-0000000000d1', 'user',
   'legacy', 'c-legacy');
)";

asio::awaitable<Pool> seeded_pool(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  auto pool = (co_await eros::store::build(executor, std::move(url))).value();
  const auto migrated = co_await eros::store::migrate(pool);
  REQUIRE(migrated.has_value());
  auto connection = (co_await pool.acquire()).value();
  const auto seeded = co_await eros::store::execute_script(*connection, std::string(SEED));
  INFO((seeded ? std::string() : to_string(seeded.error())));
  REQUIRE(seeded.has_value());
  co_return pool;
}

template <class T> asio::awaitable<std::vector<T>> fetch(Pool pool, std::string sql) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto acquired = co_await pool.acquire();
  auto connection = std::move(acquired).value();
  auto fetched = co_await eros::store::query_as<T>(std::move(sql)).fetch_all(*connection);
  co_return std::move(fetched).value();
}

Value tip() { return Value{{"tip", 1}}; }
Value params() { return Value{{"tier", "free"}}; }

// User `...c1` sends "hi" to session `...d1`.
asio::awaitable<Outcome> enqueue(Pool pool, std::string client_msg_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto outcome = co_await queue::enqueue_user_message_claimed(
      pool, id("00000000-0000-0000-0000-0000000000d1"), "hi", std::move(client_msg_id), "user",
      std::optional<Value>(tip()), id("00000000-0000-0000-0000-0000000000c1"), params());
  co_return std::move(outcome).value();
}

using QueueRow = std::tuple<std::string, std::int32_t, bool, std::optional<std::string>,
                            std::optional<Value>, Uuid, Uuid>;

std::string queue_row_sql(Uuid queue_id) {
  return std::format("SELECT status, attempts, claimed_at IS NOT NULL, last_error, params, "
                     "user_id, session_id FROM engine.chat_turn_queue WHERE id = '{}'",
                     queue_id.to_string());
}

using Count = std::tuple<std::int64_t>;

asio::awaitable<void> claimed_then_failed(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url));
  const Uuid user = id("00000000-0000-0000-0000-0000000000c1");
  const Uuid s = id("00000000-0000-0000-0000-0000000000d1");

  const auto first = co_await enqueue(pool, "c-1");
  const auto* claimed = std::get_if<Outcome::Claimed>(&first.value);
  REQUIRE(claimed != nullptr);
  const Uuid user_row = claimed->user_message_id;
  const auto claimed_row = co_await fetch<QueueRow>(pool, queue_row_sql(claimed->queue_id));
  CHECK(claimed_row == std::vector{QueueRow{"claimed", 1, true, std::nullopt, params(), user, s}});
  const auto stored = (co_await chat::message_by_id_in_session(pool, s, user_row)).value();
  const auto stored_row = stored.value_or(chat::ChatMessage{});
  CHECK(stored_row.id == user_row);
  CHECK(stored_row.client_msg_id == "c-1");
  CHECK(stored_row.metadata == tip());

  const auto in_progress = co_await enqueue(pool, "c-1");
  CHECK(in_progress == Outcome{Outcome::DuplicateInProgress{user_row}});
  const auto legacy = co_await enqueue(pool, "c-legacy");
  CHECK(legacy ==
        Outcome{Outcome::DuplicateInProgress{id("00000000-0000-0000-0000-000000000009")}});

  const auto marked =
      co_await queue::mark_failed_with_notice(pool, claimed->queue_id, "boom", "sorry");
  REQUIRE(marked.has_value());
  const auto failed_row = co_await fetch<QueueRow>(pool, queue_row_sql(claimed->queue_id));
  CHECK(failed_row == std::vector{QueueRow{"failed", 1, true, "boom", params(), user, s}});
  using Notice = std::tuple<std::string, std::optional<Uuid>, bool>;
  const auto notices = co_await fetch<Notice>(
      pool, "SELECT content, user_message_id, last_active_at > '2026-01-01T00:00:00Z' FROM "
            "engine.chat_messages m JOIN engine.chat_sessions s ON s.id = m.session_id WHERE "
            "m.role = 'system_error'");
  CHECK(notices == std::vector{Notice{"sorry", user_row, true}});
  const auto failed = co_await enqueue(pool, "c-1");
  CHECK(failed == Outcome{Outcome::DuplicateFailed{user_row}});

  // A queue id that matches nothing writes nothing.
  const auto unmatched = co_await queue::mark_failed_with_notice(
      pool, id("00000000-0000-0000-0000-00000000ffff"), "boom", "sorry");
  REQUIRE(unmatched.has_value());
  const auto notice_count = co_await fetch<Count>(
      pool, "SELECT count(*) FROM engine.chat_messages WHERE role = 'system_error'");
  CHECK(notice_count == std::vector{Count{1}});
}

asio::awaitable<void> claimed_then_done(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url));
  const Uuid user = id("00000000-0000-0000-0000-0000000000c1");
  const Uuid s = id("00000000-0000-0000-0000-0000000000d1");

  const auto first = co_await enqueue(pool, "c-1");
  const auto* claimed = std::get_if<Outcome::Claimed>(&first.value);
  REQUIRE(claimed != nullptr);
  const Uuid reply = id("00000000-0000-0000-0000-00000000aa01");
  std::vector<chat::AssistantInsert> replies(1);
  replies[0].id = reply;
  replies[0].content = "hello";
  replies[0].assistant_action_type = "reply";
  const auto batch =
      co_await chat::insert_assistant_batch(pool, s, claimed->user_message_id, std::move(replies));
  REQUIRE(batch.has_value());
  const auto done = co_await queue::mark_done(pool, claimed->queue_id);
  REQUIRE(done.has_value());
  const auto done_row = co_await fetch<QueueRow>(pool, queue_row_sql(claimed->queue_id));
  CHECK(done_row == std::vector{QueueRow{"done", 1, true, std::nullopt, params(), user, s}});

  const auto again = co_await enqueue(pool, "c-1");
  const auto* replay = std::get_if<Outcome::Replay>(&again.value);
  REQUIRE(replay != nullptr);
  CHECK(replay->user_message_id == claimed->user_message_id);
  CHECK_FALSE(replay->ghost);
  REQUIRE(replay->assistant_chain.size() == 1);
  CHECK(replay->assistant_chain[0].msg.id == reply);
  CHECK(replay->assistant_chain[0].msg.content == "hello");
  CHECK(replay->assistant_chain[0].model == std::nullopt);
  // Only one queue row was ever written for the turn.
  const auto queue_count =
      co_await fetch<Count>(pool, "SELECT count(*) FROM engine.chat_turn_queue");
  CHECK(queue_count == std::vector{Count{1}});
}

} // namespace

TEST_CASE("repo_chat_queue::claimed_duplicate_then_failed", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, claimed_then_failed(database.url()));
}

TEST_CASE("repo_chat_queue::claimed_then_done_replays", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, claimed_then_done(database.url()));
}
