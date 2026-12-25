// SPDX-License-Identifier: MIT
#include "eros/store/repo/chat.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <format>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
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

// In `...d1`: user row `m1` with metadata, assistant rows `m2` and `m3`, a notice `m4`, a voice
// user row `m5` and a user row `m6` without metadata.
constexpr std::string_view ROWS = R"(
INSERT INTO engine.chat_messages (id, session_id, role, content, channel, metadata) VALUES
  ('00000000-0000-0000-0000-000000000001', '00000000-0000-0000-0000-0000000000d1', 'user', 'a',
   NULL, '{"image_url": "x"}'),
  ('00000000-0000-0000-0000-000000000002', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   'b', NULL, '{"memory_scope": "full"}'),
  ('00000000-0000-0000-0000-000000000003', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   'c', NULL, NULL),
  ('00000000-0000-0000-0000-000000000004', '00000000-0000-0000-0000-0000000000d1',
   'system_error', 'd', NULL, NULL),
  ('00000000-0000-0000-0000-000000000005', '00000000-0000-0000-0000-0000000000d1', 'user', 'e',
   'voice', NULL),
  ('00000000-0000-0000-0000-000000000006', '00000000-0000-0000-0000-0000000000d1', 'user', 'f',
   NULL, NULL);
INSERT INTO engine.llm_generations (generation_id, task, model) VALUES ('g-1', 'chat', 'm');
)";

// `column` of message `row`.
template <class T> asio::awaitable<T> column(Pool pool, std::string column, Uuid row) {
  return scalar<T>(
      std::move(pool),
      std::format("SELECT {} FROM engine.chat_messages WHERE id = '{}'", column, row.to_string()));
}

using Reaction = std::optional<std::string>;

asio::awaitable<void> user_reactions(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));

  const auto first = (co_await chat::set_reaction(pool, m(2), "👍")).value();
  CHECK(must(first).first == "👍");
  const auto again = (co_await chat::set_reaction(pool, m(2), "👍")).value();
  CHECK(again == first);
  const auto changed = (co_await chat::set_reaction(pool, m(2), "🔥")).value();
  CHECK(must(changed).first == "🔥");
  CHECK(must(changed).second > must(first).second);
  const auto on_user_row = (co_await chat::set_reaction(pool, m(1), "👍")).value();
  CHECK(on_user_row == std::nullopt);

  const auto hers = (co_await chat::set_character_reaction_if_live(pool, D1(), m(1), "🎉")).value();
  CHECK(hers);
  // Clearing is the user's: a user row keeps hers.
  const auto cleared = co_await chat::clear_reaction(pool, m(2));
  REQUIRE(cleared.has_value());
  const auto not_cleared = co_await chat::clear_reaction(pool, m(1));
  REQUIRE(not_cleared.has_value());
  const auto after_clear = co_await column<Reaction>(pool, "reaction", m(2));
  CHECK(after_clear == std::nullopt);
  const auto time_after_clear = co_await column<std::optional<Timestamp>>(pool, "reacted_at", m(2));
  CHECK(time_after_clear == std::nullopt);
  const auto still_hers = co_await column<Reaction>(pool, "reaction", m(1));
  CHECK(still_hers == "🎉");
}

asio::awaitable<void> her_reactions(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));

  const bool written =
      (co_await chat::set_character_reaction_if_live(pool, D1(), m(1), "🎉")).value();
  CHECK(written);
  const bool second =
      (co_await chat::set_character_reaction_if_live(pool, D1(), m(1), "❤️")).value();
  CHECK_FALSE(second);
  const auto kept = co_await column<Reaction>(pool, "reaction", m(1));
  CHECK(kept == "🎉");
  const bool on_reply =
      (co_await chat::set_character_reaction_if_live(pool, D1(), m(2), "🎉")).value();
  CHECK_FALSE(on_reply);
  const bool other_session =
      (co_await chat::set_character_reaction_if_live(pool, D2(), m(6), "🎉")).value();
  CHECK_FALSE(other_session);

  co_await run_script(pool, "UPDATE engine.chat_sessions SET archived = true");
  const bool archived =
      (co_await chat::set_character_reaction_if_live(pool, D1(), m(6), "🎉")).value();
  CHECK_FALSE(archived);
  const auto none = co_await column<Reaction>(pool, "reaction", m(6));
  CHECK(none == std::nullopt);
}

asio::awaitable<void> her_reaction_time(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));
  auto holder = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*holder);
  REQUIRE(begun.has_value());
  const auto locked = co_await eros::store::execute_script(
      *holder, "SELECT 1 FROM engine.chat_sessions FOR UPDATE");
  REQUIRE(locked.has_value());

  auto writer = asio::co_spawn(
      executor, chat::set_character_reaction_if_live(pool, D1(), m(1), "🎉"), asio::use_future);
  // Until the writer waits on the session's lock.
  asio::steady_timer timer(executor);
  std::int64_t waiting = 0;
  for (int tries = 0; waiting == 0 && tries < 200; ++tries) {
    timer.expires_after(std::chrono::milliseconds(25));
    co_await timer.async_wait(asio::use_awaitable);
    waiting = co_await scalar<std::int64_t>(
        pool, "SELECT count(*) FROM pg_stat_activity WHERE datname = current_database() AND "
              "wait_event_type = 'Lock'");
  }
  REQUIRE(waiting == 1);
  const auto meanwhile =
      co_await eros::store::query_scalar<Timestamp>("SELECT clock_timestamp()").fetch_one(*holder);
  REQUIRE(meanwhile.has_value());
  const auto released = co_await eros::store::commit(*holder);
  REQUIRE(released.has_value());

  for (int tries = 0;
       writer.wait_for(std::chrono::seconds(0)) != std::future_status::ready && tries < 200;
       ++tries) {
    timer.expires_after(std::chrono::milliseconds(25));
    co_await timer.async_wait(asio::use_awaitable);
  }
  // `get` on a writer that never finished would block the thread it runs on.
  REQUIRE(writer.wait_for(std::chrono::seconds(0)) == std::future_status::ready);
  CHECK(writer.get().value());
  const auto reacted_at = co_await column<std::optional<Timestamp>>(pool, "reacted_at", m(1));
  CHECK(must(reacted_at) > *meanwhile);
}

asio::awaitable<void> marks(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));
  using Channel = std::optional<std::string>;
  using Time = std::optional<Timestamp>;

  for (const int row : {1, 2, 5}) {
    const auto marked = co_await chat::mark_user_message_product_qa(pool, m(row));
    REQUIRE(marked.has_value());
  }
  const auto marked_user = co_await column<Channel>(pool, "channel", m(1));
  CHECK(marked_user == "product_qa");
  const auto marked_reply = co_await column<Channel>(pool, "channel", m(2));
  CHECK(marked_reply == std::nullopt);
  const auto marked_voice = co_await column<Channel>(pool, "channel", m(5));
  CHECK(marked_voice == "voice");

  const auto read = (co_await chat::mark_session_read(pool, D1())).value();
  CHECK(read == 3);
  const auto read_again = (co_await chat::mark_session_read(pool, D1())).value();
  CHECK(read_again == 0);
  const auto user_unread = co_await column<Time>(pool, "read_at", m(6));
  CHECK(user_unread == std::nullopt);

  const auto consumed = co_await chat::mark_user_message_consumed(pool, m(6));
  REQUIRE(consumed.has_value());
  const auto consumed_at = co_await column<Time>(pool, "read_at", m(6));
  CHECK(consumed_at.has_value());
  const auto consumed_again = co_await chat::mark_user_message_consumed(pool, m(6));
  REQUIRE(consumed_again.has_value());
  const auto unchanged = co_await column<Time>(pool, "read_at", m(6));
  CHECK(unchanged == consumed_at);
}

using Json = std::optional<Value>;
using Text = std::optional<std::string>;
using Audit = std::tuple<std::string, Text, Text, Json, Text, Json, Json>;

asio::awaitable<Audit> audit_of(Pool pool, Uuid message) {
  return eros::store::testing::row<Audit>(
      std::move(pool), std::format("SELECT content, pre_filter_content, "
                                   "filter_model, filter_triggers, f_generation_id, "
                                   "llm_attempts, gateway_errors FROM "
                                   "engine.chat_messages WHERE id = '{}'",
                                   message.to_string()));
}

asio::awaitable<void> audits(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));

  const auto rewritten = co_await chat::set_user_input_rewrite(pool, m(1), "clean", "filter/model",
                                                               " slur\u3000", "g-1");
  REQUIRE(rewritten.has_value());
  const Audit with_reason = co_await audit_of(pool, m(1));
  CHECK(with_reason == Audit{"a", "clean", "filter/model", Value{{"reason", "slur"}}, "g-1",
                             std::nullopt, std::nullopt});
  const auto blank = co_await chat::set_user_input_rewrite(pool, m(1), "clean", "filter/model",
                                                           " \n", std::nullopt);
  REQUIRE(blank.has_value());
  const Audit without_reason = co_await audit_of(pool, m(1));
  CHECK(without_reason == Audit{"a", "clean", "filter/model", std::nullopt, std::nullopt,
                                std::nullopt, std::nullopt});

  const Value attempts = Value::array({Value{{"model", "a"}}});
  for (const int row : {1, 2}) {
    const auto failed = co_await chat::set_user_llm_failures(
        pool, m(row), std::optional<Value>(attempts), std::nullopt);
    REQUIRE(failed.has_value());
  }
  const Audit with_failures = co_await audit_of(pool, m(1));
  CHECK(with_failures ==
        Audit{"a", "clean", "filter/model", std::nullopt, std::nullopt, attempts, std::nullopt});
  const Audit of_reply = co_await audit_of(pool, m(2));
  CHECK(of_reply == Audit{"b", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                          std::nullopt});
}

asio::awaitable<void> metadata(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));
  const Value vision{{"summary", "a cat"}};

  const auto seen = co_await chat::set_user_image_vision(pool, m(1), vision, "vision/model", "g-1");
  REQUIRE(seen.has_value());
  const auto merged = co_await column<Json>(pool, "metadata", m(1));
  CHECK(merged == Value{{"image_url", "x"},
                        {"vision", vision},
                        {"vision_model", "vision/model"},
                        {"vision_generation_id", "g-1"}});
  const auto ungenerated =
      co_await chat::set_user_image_vision(pool, m(6), vision, "vision/model", std::nullopt);
  REQUIRE(ungenerated.has_value());
  const auto without_id = co_await column<Json>(pool, "metadata", m(6));
  CHECK(without_id == Value{{"vision", vision},
                            {"vision_model", "vision/model"},
                            {"vision_generation_id", nullptr}});

  const Value image{{"prompt", "p"}};
  const auto onto_reply = co_await chat::merge_assistant_image_meta(pool, D1(), m(2), image);
  REQUIRE(onto_reply.has_value());
  const auto with_image = co_await column<Json>(pool, "metadata", m(2));
  CHECK(with_image == Value{{"memory_scope", "full"}, {"image", image}});
  const auto onto_foreign = co_await chat::merge_assistant_image_meta(pool, D2(), m(3), image);
  REQUIRE(onto_foreign.has_value());
  const auto untouched = co_await column<Json>(pool, "metadata", m(3));
  CHECK(untouched == std::nullopt);
}

asio::awaitable<void> product_answer(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));
  const Value attempts = Value::array({Value{{"http_status", 507}}});
  const auto inserted = co_await chat::insert_product_qa_assistant_message(
      pool, D1(), m(1), m(20), "answer", "g-1", true, std::optional<Value>(attempts), std::nullopt);
  REQUIRE(inserted.has_value());
  const auto stored = (co_await chat::message_by_id_in_session(pool, D1(), m(20))).value();
  const chat::ChatMessage& answer = must(stored);
  CHECK(answer.role == "assistant");
  CHECK(answer.content == "answer");
  CHECK(answer.channel == "product_qa");
  CHECK(answer.assistant_action_type == "reply");
  CHECK(answer.user_message_id == m(1));
  CHECK(answer.generation_id == "g-1");
  CHECK(answer.truncated);
  const auto stored_attempts = co_await column<Json>(pool, "llm_attempts", m(20));
  CHECK(stored_attempts == attempts);
  const auto stored_errors = co_await column<Json>(pool, "gateway_errors", m(20));
  CHECK(stored_errors == std::nullopt);
}

asio::awaitable<void> instructions(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));
  const Value quote{{"reply_to_message_id", m(2).to_string()}};

  chat::AssistantInsert picture;
  picture.id = m(20);
  picture.content = "";
  picture.assistant_action_type = "reply";
  picture.metadata = Value{{"image", Value::object()}};
  const Uuid user_row =
      (co_await chat::insert_instruction_turn(pool, D1(), "bluer", m(2), std::move(picture)))
          .value();
  const auto stored_user = (co_await chat::message_by_id_in_session(pool, D1(), user_row)).value();
  CHECK(must(stored_user).role == "user");
  CHECK(must(stored_user).content == "bluer");
  CHECK(must(stored_user).metadata == quote);
  const auto stored_picture = (co_await chat::message_by_id_in_session(pool, D1(), m(20))).value();
  CHECK(must(stored_picture).user_message_id == user_row);
  CHECK(must(stored_picture).sent_at > must(stored_user).sent_at);
  const auto chain = (co_await chat::replay_chain(pool, user_row)).value();
  REQUIRE(chain.size() == 1);
  CHECK(chain[0].msg == must(stored_picture));

  const Uuid alone = (co_await chat::insert_instruction_row(pool, D1(), "greener", m(2))).value();
  const auto stored_alone = (co_await chat::message_by_id_in_session(pool, D1(), alone)).value();
  CHECK(must(stored_alone).metadata == quote);

  // `m2` was sent before `alone`: it moves to a microsecond after it, and then stays.
  const auto nudged = co_await chat::nudge_sent_at_after(pool, m(2), alone);
  REQUIRE(nudged.has_value());
  const std::string gap = std::format("SELECT (extract(epoch FROM a.sent_at - b.sent_at) * 1000000)"
                                      "::int8 FROM engine.chat_messages a, engine.chat_messages b "
                                      "WHERE a.id = '{}' AND b.id = '{}'",
                                      m(2).to_string(), alone.to_string());
  const auto after_nudge = co_await scalar<std::int64_t>(pool, gap);
  CHECK(after_nudge == 1);
  const auto earlier = co_await chat::nudge_sent_at_after(pool, m(2), m(1));
  REQUIRE(earlier.has_value());
  const auto after_noop = co_await scalar<std::int64_t>(pool, gap);
  CHECK(after_noop == 1);
}

} // namespace

TEST_CASE("repo_chat_marks::user_reaction_on_assistant_rows", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, user_reactions(database.url()));
}

TEST_CASE("repo_chat_marks::her_reaction_once_and_only_when_live", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, her_reactions(database.url()));
}

TEST_CASE("repo_chat_marks::her_reaction_is_stamped_when_written", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, her_reaction_time(database.url()));
}

TEST_CASE("repo_chat_marks::product_qa_and_read_marks", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, marks(database.url()));
}

TEST_CASE("repo_chat_marks::input_rewrite_and_failures", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, audits(database.url()));
}

TEST_CASE("repo_chat_marks::vision_and_image_metadata_merge", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, metadata(database.url()));
}

TEST_CASE("repo_chat_marks::product_qa_answer", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, product_answer(database.url()));
}

TEST_CASE("repo_chat_marks::instruction_rows", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, instructions(database.url()));
}
