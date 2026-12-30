// SPDX-License-Identifier: MIT
#include "eros/store/repo/chat.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/pool.hpp"
#include "support/lock_test.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

// Assertions never hold a `co_await`: GCC 14 keeps the awaited result of an assertion's operand
// past its lifetime. Each result is awaited into a local first.

namespace {

namespace asio = boost::asio;
namespace chat = eros::store::repo::chat;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::finished;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;
using eros::store::testing::until_waiting;

// The message `...00NN`.
Uuid m(int n) { return id(std::format("00000000-0000-0000-0000-{:012}", n)); }
Uuid D1() { return id("00000000-0000-0000-0000-0000000000d1"); }
Uuid D2() { return id("00000000-0000-0000-0000-0000000000d2"); }

// Voice user rows `m1` ("one") and `m2` ("two") of `...d2`, and a text one, `m3`, after them.
constexpr std::string_view ROWS = R"(
INSERT INTO engine.chat_messages
  (id, session_id, role, content, sent_at, channel, client_msg_id, metadata)
VALUES
  ('00000000-0000-0000-0000-000000000001', '00000000-0000-0000-0000-0000000000d2', 'user', 'one',
   '2026-12-01T00:00:01Z', 'voice', 'c-1', NULL),
  ('00000000-0000-0000-0000-000000000002', '00000000-0000-0000-0000-0000000000d2', 'user', 'two',
   '2026-12-01T00:00:02Z', 'voice', 'c-2', '{"tier": "free"}'),
  ('00000000-0000-0000-0000-000000000003', '00000000-0000-0000-0000-0000000000d2', 'user',
   'typed', '2026-12-01T00:00:03Z', NULL, 'c-3', NULL);
INSERT INTO engine.llm_generations (generation_id, task, model) VALUES
  ('g-1', 'voice', 'm'), ('g-2', 'voice', 'm');
UPDATE engine.chat_sessions SET last_active_at = '2026-01-01T00:00:00Z';
)";

constexpr std::string_view REWIND =
    "UPDATE engine.chat_sessions SET last_active_at = '2026-01-01T00:00:00Z'";
constexpr std::string_view BUMPED = "SELECT last_active_at > '2026-01-01T00:00:00Z' FROM "
                                    "engine.chat_sessions WHERE id = "
                                    "'00000000-0000-0000-0000-0000000000d2'";

using Json = std::optional<Value>;
using Text = std::optional<std::string>;
// Id, content, generation, truncated, metadata, attempts.
using Reply = std::tuple<Uuid, std::string, Text, bool, Json, Json>;

asio::awaitable<Reply> reply_to(Pool pool, Uuid user_row) {
  return eros::store::testing::row<Reply>(
      std::move(pool),
      std::format("SELECT id, content, generation_id, truncated, metadata, llm_attempts "
                  "FROM engine.chat_messages WHERE user_message_id = '{}' AND role = "
                  "'assistant' AND channel = 'voice' AND assistant_action_type = 'reply'",
                  user_row.to_string()));
}

asio::awaitable<std::int64_t> replies_to(Pool pool, Uuid user_row) {
  return scalar<std::int64_t>(std::move(pool),
                              std::format("SELECT count(*) FROM engine.chat_messages WHERE "
                                          "user_message_id = '{}'",
                                          user_row.to_string()));
}

asio::awaitable<Json> metadata_of(Pool pool, Uuid row) {
  return scalar<Json>(
      std::move(pool),
      std::format("SELECT metadata FROM engine.chat_messages WHERE id = '{}'", row.to_string()));
}

// The generator's write of `row`, answering `user_row`, with metadata and attempts of its own.
asio::awaitable<void> generate(Pool pool, Uuid user_row, Uuid row, std::string content,
                               std::string generation_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Value metadata{{"by", generation_id}};
  const Value attempts = Value::array({Value{{"by", generation_id}}});
  const auto done = co_await chat::insert_voice_assistant_message(
      pool, D2(), user_row, row, std::move(content), generation_id, false,
      std::optional<Value>(metadata), std::optional<Value>(attempts), std::nullopt);
  REQUIRE(done.has_value());
}

asio::awaitable<void> user_turns(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));

  const auto fresh = (co_await chat::insert_voice_user_message(
                          pool, D2(), "hi", "c-9", std::optional<Value>(Value{{"n", 1}})))
                         .value();
  const auto* inserted = std::get_if<chat::VoiceUserInsert::Inserted>(&fresh.value);
  REQUIRE(inserted != nullptr);
  const auto stored =
      (co_await chat::message_by_id_in_session(pool, D2(), inserted->message_id)).value();
  CHECK(must(stored).role == "user");
  CHECK(must(stored).content == "hi");
  CHECK(must(stored).channel == "voice");
  CHECK(must(stored).client_msg_id == "c-9");
  CHECK(must(stored).metadata == Value{{"n", 1}});
  const bool bumped = co_await scalar<bool>(pool, std::string(BUMPED));
  CHECK(bumped);

  // A repeat, and a key a text row holds, are both duplicates and do not count as activity.
  co_await run_script(pool, std::string(REWIND));
  const auto again =
      (co_await chat::insert_voice_user_message(pool, D2(), "hi", "c-9", std::nullopt)).value();
  CHECK(again == chat::VoiceUserInsert{chat::VoiceUserInsert::Duplicate{inserted->message_id}});
  const auto of_text =
      (co_await chat::insert_voice_user_message(pool, D2(), "hi", "c-3", std::nullopt)).value();
  CHECK(of_text == chat::VoiceUserInsert{chat::VoiceUserInsert::Duplicate{m(3)}});
  const bool bumped_again = co_await scalar<bool>(pool, std::string(BUMPED));
  CHECK_FALSE(bumped_again);
}

asio::awaitable<void> repair_states(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));
  using State = std::optional<chat::VoiceTurnRepair>;

  const State fresh = (co_await chat::voice_turn_repair_state(pool, m(1))).value();
  CHECK(fresh == chat::VoiceTurnRepair{.has_reply = false, .interrupted = false, .content = "one"});
  co_await generate(pool, m(1), m(11), "answer", "g-1");
  const State answered = (co_await chat::voice_turn_repair_state(pool, m(1))).value();
  CHECK(answered ==
        chat::VoiceTurnRepair{.has_reply = true, .interrupted = false, .content = "one"});
  const auto cut = co_await chat::upsert_voice_interrupt(pool, D2(), m(1), m(21), "ans");
  REQUIRE(cut.has_value());
  const State interrupted = (co_await chat::voice_turn_repair_state(pool, m(1))).value();
  CHECK(interrupted ==
        chat::VoiceTurnRepair{.has_reply = true, .interrupted = true, .content = "one"});
  const auto unheard = co_await chat::upsert_voice_interrupt(pool, D2(), m(2), m(22), "");
  REQUIRE(unheard.has_value());
  const State silent = (co_await chat::voice_turn_repair_state(pool, m(2))).value();
  CHECK(silent == chat::VoiceTurnRepair{.has_reply = false, .interrupted = true, .content = "two"});

  // A text row, a reply and an unknown id are no voice user turn.
  for (const int row : {3, 11, 99}) {
    const State none = (co_await chat::voice_turn_repair_state(pool, m(row))).value();
    CHECK(none == std::nullopt);
  }
}

asio::awaitable<void> interrupts(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));
  const Value marker{{"voice_interrupt", true}};

  // No reply yet, something heard: the reply is what was heard, and a generator still running
  // afterwards adds its audit alone.
  const auto first =
      (co_await chat::upsert_voice_interrupt(pool, D2(), m(1), m(21), "heard")).value();
  CHECK(first == m(21));
  const bool bumped = co_await scalar<bool>(pool, std::string(BUMPED));
  CHECK(bumped);
  const Json marked = co_await metadata_of(pool, m(1));
  CHECK(marked == marker);
  const Reply heard = co_await reply_to(pool, m(1));
  CHECK(heard == Reply{m(21), "heard", std::nullopt, true, marker, std::nullopt});
  co_await generate(pool, m(1), m(11), "heard and more", "g-1");
  const Reply audited = co_await reply_to(pool, m(1));
  CHECK(audited ==
        Reply{m(21), "heard", "g-1", true, marker, Value::array({Value{{"by", "g-1"}}})});

  // No reply yet, nothing heard: none is written, then or by the generator later.
  const auto nothing = (co_await chat::upsert_voice_interrupt(pool, D2(), m(2), m(22), "")).value();
  CHECK(nothing == std::nullopt);
  const Json marked_too = co_await metadata_of(pool, m(2));
  CHECK(marked_too == Value{{"tier", "free"}, {"voice_interrupt", true}});
  co_await generate(pool, m(2), m(12), "never heard", "g-2");
  const auto none = co_await replies_to(pool, m(2));
  CHECK(none == 0);
}

// The generator and the interrupt both hold the user row from before they read until they commit.
asio::awaitable<void> one_at_a_time(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));

  // The generator waits for an interrupt that has marked the turn unheard, then writes no reply.
  auto holder = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*holder);
  REQUIRE(begun.has_value());
  const auto marked = co_await eros::store::execute_script(
      *holder, "UPDATE engine.chat_messages SET metadata = '{\"voice_interrupt\": true}' WHERE id "
               "= '00000000-0000-0000-0000-000000000001'");
  REQUIRE(marked.has_value());
  auto generator = asio::co_spawn(
      executor,
      chat::insert_voice_assistant_message(pool, D2(), m(1), m(11), "never heard", std::nullopt,
                                           false, std::nullopt, std::nullopt, std::nullopt),
      asio::use_future);
  co_await until_waiting(pool, 1);
  const auto interrupted = co_await eros::store::commit(*holder);
  REQUIRE(interrupted.has_value());
  const auto generated = co_await finished(std::move(generator));
  REQUIRE(generated.has_value());
  const auto none = co_await replies_to(pool, m(1));
  CHECK(none == 0);

  // The interrupt waits for a generator that has written its reply, then marks that reply.
  const auto begun_again = co_await eros::store::begin(*holder);
  REQUIRE(begun_again.has_value());
  const auto written = co_await eros::store::execute_script(
      *holder,
      "SELECT 1 FROM engine.chat_messages WHERE id = '00000000-0000-0000-0000-000000000002' FOR "
      "UPDATE; INSERT INTO engine.chat_messages (id, session_id, role, content, user_message_id, "
      "assistant_action_type, channel) VALUES ('00000000-0000-0000-0000-000000000012', "
      "'00000000-0000-0000-0000-0000000000d2', 'assistant', 'answer', "
      "'00000000-0000-0000-0000-000000000002', 'reply', 'voice')");
  REQUIRE(written.has_value());
  auto interrupt = asio::co_spawn(
      executor, chat::upsert_voice_interrupt(pool, D2(), m(2), m(22), ""), asio::use_future);
  co_await until_waiting(pool, 1);
  const auto replied = co_await eros::store::commit(*holder);
  REQUIRE(replied.has_value());
  const auto unheard = (co_await finished(std::move(interrupt))).value();
  CHECK(unheard == m(12));
  const Reply reply = co_await reply_to(pool, m(2));
  CHECK(reply == Reply{m(12), "answer", std::nullopt, false, Value{{"voice_interrupt", true}},
                       std::nullopt});
}

asio::awaitable<void> interrupts_after_reply(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));
  const Value attempts = Value::array({Value{{"by", "g-2"}}});

  // Two generators of one turn: one row, the later one's text and audit, the first one's metadata.
  co_await generate(pool, m(1), m(11), "first", "g-1");
  const bool bumped = co_await scalar<bool>(pool, std::string(BUMPED));
  CHECK(bumped);
  co_await generate(pool, m(1), m(12), "second", "g-2");
  const Reply replaced = co_await reply_to(pool, m(1));
  CHECK(replaced == Reply{m(11), "second", "g-2", false, Value{{"by", "g-1"}}, attempts});

  // Nothing heard of a finished reply: it is marked and keeps its text.
  const Value both{{"by", "g-1"}, {"voice_interrupt", true}};
  const auto unheard = (co_await chat::upsert_voice_interrupt(pool, D2(), m(1), m(21), "")).value();
  CHECK(unheard == m(11));
  const Reply marked = co_await reply_to(pool, m(1));
  CHECK(marked == Reply{m(11), "second", "g-2", false, both, attempts});
  // Part of it heard: its text is cut and its audit stays.
  const auto cut = (co_await chat::upsert_voice_interrupt(pool, D2(), m(1), m(22), "sec")).value();
  CHECK(cut == m(11));
  const Reply shortened = co_await reply_to(pool, m(1));
  CHECK(shortened == Reply{m(11), "sec", "g-2", true, both, attempts});
  const auto rows = co_await replies_to(pool, m(1));
  CHECK(rows == 1);
}

asio::awaitable<void> latest_turns(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));
  using Lookup = chat::LatestTurnLookup;
  const auto older = (co_await chat::resolve_latest_voice_user_turn(pool, D2(), "c-1")).value();
  CHECK(older == Lookup{Lookup::Stale{}});
  const auto newest = (co_await chat::resolve_latest_voice_user_turn(pool, D2(), "c-2")).value();
  CHECK(newest == Lookup{Lookup::Latest{m(2)}});
  const auto text = (co_await chat::resolve_latest_voice_user_turn(pool, D2(), "c-3")).value();
  CHECK(text == Lookup{Lookup::NotFound{}});
  const auto elsewhere = (co_await chat::resolve_latest_voice_user_turn(pool, D1(), "c-2")).value();
  CHECK(elsewhere == Lookup{Lookup::NotFound{}});
}

asio::awaitable<void> siblings(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel, last_active_at, archived)
VALUES
  ('00000000-0000-0000-0000-0000000000e1', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'voice', '2026-12-01T00:00:00Z', false),
  ('00000000-0000-0000-0000-0000000000e2', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'voice', '2026-12-02T00:00:00Z', false),
  ('00000000-0000-0000-0000-0000000000e3', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'voice', '2026-12-03T00:00:00Z', true);
)");
  const Uuid user = id("00000000-0000-0000-0000-0000000000c1");
  const Uuid instance = id("00000000-0000-0000-0000-0000000000b1");
  const Uuid other = id("00000000-0000-0000-0000-0000000000b2");
  const auto sibling =
      (co_await chat::latest_sibling_voice_session(pool, user, instance, D2())).value();
  CHECK(must(sibling).id == id("00000000-0000-0000-0000-0000000000e2"));
  const auto none = (co_await chat::latest_sibling_voice_session(pool, user, other, D2())).value();
  CHECK(none == std::nullopt);

  const Value snapshot{{"place", "home"}};
  const auto written = (co_await chat::set_voice_bootstrap(pool, D2(), snapshot)).value();
  CHECK(written == 1);
  const auto again =
      (co_await chat::set_voice_bootstrap(pool, D2(), Value{{"place", "bar"}})).value();
  CHECK(again == 0);
  const auto session = (co_await chat::get_session(pool, D2())).value();
  CHECK(must(session).metadata == Value{{"voice_bootstrap", snapshot}});
}

} // namespace

TEST_CASE("repo_chat_voice::insert_user_message_once_per_client_msg_id", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, user_turns(database.url()));
}

TEST_CASE("repo_chat_voice::repair_state_of_each_turn", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, repair_states(database.url()));
}

TEST_CASE("repo_chat_voice::interrupt_before_a_reply", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, interrupts(database.url()));
}

TEST_CASE("repo_chat_voice::generator_and_interrupt_one_at_a_time", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, one_at_a_time(database.url()));
}

TEST_CASE("repo_chat_voice::interrupt_after_a_reply", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, interrupts_after_reply(database.url()));
}

TEST_CASE("repo_chat_voice::latest_turn_lookup_stays_in_the_voice_channel", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, latest_turns(database.url()));
}

TEST_CASE("repo_chat_voice::sibling_session_and_bootstrap", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, siblings(database.url()));
}
