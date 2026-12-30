// SPDX-License-Identifier: MIT
#include "eros/store/repo/chat.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

// Assertions never hold a `co_await`: GCC 14 keeps the awaited result of an assertion's operand
// past its lifetime. Each result is awaited into a local first.

namespace {

namespace asio = boost::asio;
namespace chat = eros::store::repo::chat;
using eros::core::Timestamp;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

// The message `...00NN`.
Uuid m(int n) { return id(std::format("00000000-0000-0000-0000-{:012}", n)); }
Uuid D1() { return id("00000000-0000-0000-0000-0000000000d1"); }
Uuid D2() { return id("00000000-0000-0000-0000-0000000000d2"); }

chat::ProactiveInsert greeting(Uuid row, std::string occasion, std::string local_date) {
  return chat::ProactiveInsert{
      .id = row,
      .content = "hello",
      .generation_id = std::nullopt,
      .metadata = Value{{"proactive", std::move(occasion)}, {"local_date", std::move(local_date)}},
      .llm_attempts = std::nullopt,
      .gateway_errors = std::nullopt,
  };
}

chat::ProactiveInsert opener(Uuid row, std::string open_key) {
  return chat::ProactiveInsert{
      .id = row,
      .content = "you're here",
      .generation_id = std::nullopt,
      .metadata = Value{{"proactive", "just_opened"}, {"open_key", std::move(open_key)}},
      .llm_attempts = std::nullopt,
      .gateway_errors = std::nullopt,
  };
}

using Message = std::optional<chat::ChatMessage>;

asio::awaitable<Message> greet(Pool pool, Uuid session, Timestamp since,
                               chat::ProactiveInsert row) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto inserted = co_await chat::insert_proactive_message(pool, session, since, std::move(row));
  co_return std::move(inserted).value();
}
asio::awaitable<Message> open(Pool pool, Uuid session, Timestamp since, chat::ProactiveInsert row) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto inserted = co_await chat::insert_open_message(pool, session, since, std::move(row));
  co_return std::move(inserted).value();
}

// Every session last active long ago, and whether `...d1` was active since.
constexpr std::string_view REWIND =
    "UPDATE engine.chat_sessions SET last_active_at = '2026-01-01T00:00:00Z'";
constexpr std::string_view BUMPED = "SELECT last_active_at > '2026-01-01T00:00:00Z' FROM "
                                    "engine.chat_sessions WHERE id = "
                                    "'00000000-0000-0000-0000-0000000000d1'";

asio::awaitable<void> one_key(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(REWIND));
  // Before every row, so that only the unique index can refuse: dated greetings do not count.
  const Timestamp since = at("2026-01-01T00:00:00Z");

  auto first_row = greeting(m(1), "holiday", "2026-09-25");
  first_row.llm_attempts = Value::array({Value{{"model", "a"}}});
  const auto first = co_await greet(pool, D1(), since, std::move(first_row));
  CHECK(must(first).id == m(1));
  CHECK(must(first).role == "assistant");
  CHECK(must(first).assistant_action_type == "proactive");
  CHECK(must(first).user_message_id == std::nullopt);
  CHECK(must(first).metadata == Value{{"proactive", "holiday"}, {"local_date", "2026-09-25"}});
  const bool bumped = co_await scalar<bool>(pool, std::string(BUMPED));
  CHECK(bumped);
  const auto attempts =
      co_await scalar<std::optional<Value>>(pool, "SELECT llm_attempts FROM engine.chat_messages");
  CHECK(attempts == Value::array({Value{{"model", "a"}}}));

  co_await run_script(pool, std::string(REWIND));
  const auto same_day = co_await greet(pool, D1(), since, greeting(m(2), "birthday", "2026-09-25"));
  CHECK(same_day == std::nullopt);
  const bool bumped_by_nothing = co_await scalar<bool>(pool, std::string(BUMPED));
  CHECK_FALSE(bumped_by_nothing);
  const auto next_day = co_await greet(pool, D1(), since, greeting(m(3), "birthday", "2026-09-26"));
  CHECK(next_day.has_value());
  const auto other_session =
      co_await greet(pool, D2(), since, greeting(m(4), "holiday", "2026-09-25"));
  CHECK(other_session.has_value());

  // After every row, so that openers do not refuse each other by having been sent.
  const Timestamp later = at("2100-01-01T00:00:00Z");
  const auto opened = co_await open(pool, D1(), since, opener(m(5), "visit-1"));
  CHECK(opened.has_value());
  const auto same_key = co_await open(pool, D1(), later, opener(m(6), "visit-1"));
  CHECK(same_key == std::nullopt);
  const auto other_key = co_await open(pool, D1(), later, opener(m(7), "visit-2"));
  CHECK(other_key.has_value());

  const auto on_day = (co_await chat::proactive_greeting_on(pool, D1(), "2026-09-25")).value();
  CHECK(on_day == first);
  const auto no_day = (co_await chat::proactive_greeting_on(pool, D1(), "2026-09-24")).value();
  CHECK(no_day == std::nullopt);
  const auto by_key = (co_await chat::open_message(pool, D1(), "visit-1")).value();
  CHECK(by_key == opened);
  const auto no_key = (co_await chat::open_message(pool, D2(), "visit-1")).value();
  CHECK(no_key == std::nullopt);
}

asio::awaitable<void> yields(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), R"(
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES
  ('00000000-0000-0000-0000-000000000001', '00000000-0000-0000-0000-0000000000d1', 'user', 'hi',
   '2026-12-01T10:00:00Z');
)");
  const Timestamp sent = at("2026-12-01T10:00:00Z");
  const Timestamp just_after = at("2026-12-01T10:00:00.000001Z");

  const bool since_sent = (co_await chat::has_message_since(pool, D1(), sent)).value();
  CHECK(since_sent);
  const bool since_after = (co_await chat::has_message_since(pool, D1(), just_after)).value();
  CHECK_FALSE(since_after);

  const auto blocked = co_await greet(pool, D1(), sent, greeting(m(2), "holiday", "2026-12-01"));
  CHECK(blocked == std::nullopt);
  const auto blocked_opener = co_await open(pool, D1(), sent, opener(m(3), "visit-1"));
  CHECK(blocked_opener == std::nullopt);
  const auto lands =
      co_await greet(pool, D1(), just_after, greeting(m(4), "holiday", "2026-12-01"));
  CHECK(lands.has_value());
  // A dated greeting is not a message; an opener is one.
  const bool since_greeting = (co_await chat::has_message_since(pool, D1(), just_after)).value();
  CHECK_FALSE(since_greeting);
  const auto opened = co_await open(pool, D1(), just_after, opener(m(5), "visit-1"));
  CHECK(opened.has_value());
  const bool since_opener = (co_await chat::has_message_since(pool, D1(), just_after)).value();
  CHECK(since_opener);
  const auto next_day =
      co_await greet(pool, D1(), just_after, greeting(m(6), "holiday", "2026-12-02"));
  CHECK(next_day == std::nullopt);
}

} // namespace

TEST_CASE("repo_chat_proactive::one_row_per_key", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, one_key(database.url()));
}

TEST_CASE("repo_chat_proactive::yields_to_a_message_since", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, yields(database.url()));
}
