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
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <memory>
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

using Enqueued = queue::EnqueueOutcome;

// User `...c1` sends "hi" to session `...d1` for the queue worker.
asio::awaitable<Enqueued> enqueue_pending(Pool pool, std::string client_msg_id,
                                          std::int64_t pending_cap) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto outcome = co_await queue::enqueue_user_message(
      pool, id("00000000-0000-0000-0000-0000000000d1"), "hi", std::move(client_msg_id), "user",
      std::optional<Value>(tip()), id("00000000-0000-0000-0000-0000000000c1"), params(),
      pending_cap);
  co_return std::move(outcome).value();
}

asio::awaitable<void> enqueued_outcomes(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url));
  const Uuid user = id("00000000-0000-0000-0000-0000000000c1");
  const Uuid s = id("00000000-0000-0000-0000-0000000000d1");

  const auto first = co_await enqueue_pending(pool, "c-1", 2);
  const auto* queued = std::get_if<Enqueued::Queued>(&first.value);
  REQUIRE(queued != nullptr);
  const Uuid user_row = queued->user_message_id;
  const auto row = co_await fetch<QueueRow>(pool, queue_row_sql(queued->queue_id));
  CHECK(row == std::vector{QueueRow{"pending", 0, false, std::nullopt, params(), user, s}});
  const auto repeat = co_await enqueue_pending(pool, "c-1", 2);
  CHECK(repeat == Enqueued{Enqueued::AlreadyQueued{user_row}});
  const auto legacy = co_await enqueue_pending(pool, "c-legacy", 2);
  CHECK(legacy == Enqueued{Enqueued::AlreadyQueued{id("00000000-0000-0000-0000-000000000009")}});

  // The cap counts pending and claimed turns, and a refused send leaves no user row.
  const auto claimed = (co_await queue::claim_next(pool)).value();
  CHECK(claimed.has_value());
  const auto second = co_await enqueue_pending(pool, "c-2", 2);
  CHECK(std::holds_alternative<Enqueued::Queued>(second.value));
  const auto capped = co_await enqueue_pending(pool, "c-3", 2);
  CHECK(capped == Enqueued{Enqueued::DepthExceeded{}});
  const bool stored = (co_await chat::has_user_message(pool, s, "c-3")).value();
  CHECK_FALSE(stored);
  // A repeat is answered before the cap is looked at.
  const auto repeat_at_cap = co_await enqueue_pending(pool, "c-1", 0);
  CHECK(repeat_at_cap == Enqueued{Enqueued::AlreadyQueued{user_row}});

  const auto failed = co_await queue::mark_failed_with_notice(pool, queued->queue_id, "boom", "x");
  REQUIRE(failed.has_value());
  const auto after_failure = co_await enqueue_pending(pool, "c-1", 2);
  CHECK(after_failure == Enqueued{Enqueued::Failed{user_row}});
  const auto ghosted = co_await chat::mark_user_message_ghosted(pool, user_row);
  REQUIRE(ghosted.has_value());
  const auto after_ghost = co_await enqueue_pending(pool, "c-1", 2);
  CHECK(after_ghost == Enqueued{Enqueued::AlreadyCompleted{user_row}});
}

// Queue row `n` of session `...00MM`, its user row `...10NN`, created at second `created` and,
// when `claimed_ago` is not empty, claimed that long ago with `attempts`.
std::string queue_sql(int n, std::string_view session, int created, std::string_view claimed_ago,
                      int attempts) {
  const std::string claimed_at =
      claimed_ago.empty() ? "NULL" : std::format("now() - interval '{}'", claimed_ago);
  return std::format(
      "INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES "
      "('00000000-0000-0000-0000-0000000010{0:02}', '{1}', 'user', 'q');"
      "INSERT INTO engine.chat_turn_queue (id, session_id, user_message_id, user_id, "
      "status, attempts, claimed_at, created_at) VALUES "
      "('00000000-0000-0000-0000-0000000020{0:02}', '{1}', "
      "'00000000-0000-0000-0000-0000000010{0:02}', "
      "'00000000-0000-0000-0000-0000000000c1', '{2}', {3}, {4}, "
      "'2026-12-01T00:00:00Z'::timestamptz + {5} * interval '1 second');",
      n, session, claimed_ago.empty() ? "pending" : "claimed", attempts, claimed_at, created);
}
Uuid queue_id(int n) { return id(std::format("00000000-0000-0000-0000-0000000020{:02}", n)); }
Uuid message_id(int n) { return id(std::format("00000000-0000-0000-0000-0000000010{:02}", n)); }

// The text of session `n` of the eight `more_sessions` makes.
std::string session_text(int n) {
  return std::format("00000000-0000-0000-0000-0000000030{:02}", n);
}
std::string more_sessions() {
  std::string sql;
  for (int n = 0; n < 8; ++n) {
    sql +=
        std::format("INSERT INTO engine.chat_sessions (id, user_id, instance_id, last_active_at) "
                    "VALUES ('{}', '00000000-0000-0000-0000-0000000000c1', "
                    "'00000000-0000-0000-0000-0000000000b1', '2026-01-01T00:00:00Z');",
                    session_text(n));
  }
  return sql;
}

asio::awaitable<void> run_sql(Pool pool, std::string sql) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = (co_await pool.acquire()).value();
  const auto done = co_await eros::store::execute_script(*connection, std::move(sql));
  INFO((done ? std::string() : to_string(done.error())));
  REQUIRE(done.has_value());
}

// A worker: `claim_next` until there is nothing to claim, onto `mine`. After its first claim it
// waits for the other worker's, so that neither takes every turn alone. A claim that fails, or a
// worker that never claims, fails the test.
asio::awaitable<void> claim_all(Pool pool, std::shared_ptr<std::vector<Uuid>> mine,
                                std::shared_ptr<const std::vector<Uuid>> other) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  asio::steady_timer timer(executor);
  while (true) {
    const auto turn = co_await queue::claim_next(pool);
    INFO((turn ? std::string() : to_string(turn.error())));
    REQUIRE(turn.has_value());
    if (!*turn) {
      break;
    }
    mine->push_back((*turn)->queue_id);
    for (int tries = 0; other->empty() && tries < 200; ++tries) {
      timer.expires_after(std::chrono::milliseconds(25));
      co_await timer.async_wait(asio::use_awaitable);
    }
    REQUIRE_FALSE(other->empty());
  }
  CHECK_FALSE(mine->empty());
}

asio::awaitable<void> claims(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url));
  const auto empty = (co_await queue::claim_next(pool)).value();
  CHECK(empty == std::nullopt);

  // Session 0 holds rows 1 (oldest of all) and 3, session 1 row 2, session 2 a claimed row 4 and
  // row 5. By their newest pending rows, session 1 has waited longer than session 0.
  co_await run_sql(pool, more_sessions() + queue_sql(1, session_text(0), 1, "", 0) +
                             queue_sql(2, session_text(1), 2, "", 1) +
                             queue_sql(3, session_text(0), 3, "", 0) +
                             queue_sql(4, session_text(2), 0, "1 second", 1) +
                             queue_sql(5, session_text(2), 0, "", 0));
  const auto first = (co_await queue::claim_next(pool)).value();
  CHECK(first == queue::ClaimedTurn{
                     .queue_id = queue_id(2),
                     .session_id = id(session_text(1)),
                     .user_message_id = message_id(2),
                     .user_id = id("00000000-0000-0000-0000-0000000000c1"),
                     .attempts = 2,
                     .params = std::nullopt,
                 });
  const auto second = (co_await queue::claim_next(pool)).value();
  CHECK(second.value_or(queue::ClaimedTurn{}).queue_id == queue_id(3));
  // Every session left has a claimed row.
  const auto blocked = (co_await queue::claim_next(pool)).value();
  CHECK(blocked == std::nullopt);

  const auto released = co_await queue::release(pool, queue_id(3), "try again");
  REQUIRE(released.has_value());
  using Released = std::tuple<std::string, std::int32_t, bool, std::optional<std::string>>;
  const auto row = co_await fetch<Released>(
      pool, "SELECT status, attempts, claimed_at IS NULL, last_error FROM engine.chat_turn_queue "
            "WHERE id = '00000000-0000-0000-0000-000000002003'");
  CHECK(row == std::vector{Released{"pending", 1, true, "try again"}});
  const auto again = (co_await queue::claim_next(pool)).value();
  CHECK(again.value_or(queue::ClaimedTurn{}).queue_id == queue_id(3));
  CHECK(again.value_or(queue::ClaimedTurn{}).attempts == 2);
}

asio::awaitable<void> concurrent_claims(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const Pool pool = co_await seeded_pool(std::move(url));
  // Two turns in each of eight sessions; the newer of each, the even ones, can be claimed.
  std::string sql = more_sessions();
  for (int n = 0; n < 8; ++n) {
    sql += queue_sql((2 * n) + 1, session_text(n), n, "", 0);
    sql += queue_sql((2 * n) + 2, session_text(n), n + 10, "", 0);
  }
  co_await run_sql(pool, std::move(sql));

  // A row another transaction holds is passed over, not waited for.
  auto holder = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*holder);
  REQUIRE(begun.has_value());
  const auto locked = co_await eros::store::execute_script(
      *holder, "SELECT 1 FROM engine.chat_turn_queue WHERE id = "
               "'00000000-0000-0000-0000-000000002002' FOR UPDATE");
  REQUIRE(locked.has_value());
  const auto passed_over = (co_await queue::claim_next(pool)).value();
  CHECK(passed_over.value_or(queue::ClaimedTurn{}).queue_id == queue_id(4));
  const auto unlocked = co_await eros::store::rollback(*holder);
  REQUIRE(unlocked.has_value());

  // Two workers at once, each claim on a connection of its own.
  auto first = std::make_shared<std::vector<Uuid>>();
  auto second = std::make_shared<std::vector<Uuid>>();
  using boost::asio::experimental::awaitable_operators::operator&&;
  co_await (claim_all(pool, first, second) && claim_all(pool, second, first));
  std::vector<Uuid> claimed = *first;
  claimed.insert(claimed.end(), second->begin(), second->end());
  std::ranges::sort(claimed);
  std::vector<Uuid> expected;
  for (const int n : {2, 6, 8, 10, 12, 14, 16}) {
    expected.push_back(queue_id(n));
  }
  CHECK(claimed == expected);
}

asio::awaitable<void> reaps(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url));
  using std::chrono::seconds;
  // Claims two minutes old: one at 1 attempt, and three at 3, two of them in session 1 and one in
  // session 2. A young one at 3.
  co_await run_sql(pool, more_sessions() + queue_sql(1, session_text(0), 1, "2 minutes", 1) +
                             queue_sql(2, session_text(1), 2, "2 minutes", 3) +
                             queue_sql(3, session_text(1), 3, "2 minutes", 3) +
                             queue_sql(4, session_text(2), 4, "2 minutes", 3) +
                             queue_sql(5, session_text(3), 5, "10 seconds", 3));
  const auto early = (co_await queue::reap_stale(pool, seconds(600), 3, "sorry")).value();
  CHECK(early.empty());

  auto reaped = (co_await queue::reap_stale(pool, seconds(60), 3, "sorry")).value();
  std::ranges::sort(reaped, {}, &queue::ReapedTurn::queue_id);
  const Uuid s1 = id(session_text(1));
  const Uuid s2 = id(session_text(2));
  CHECK(reaped ==
        std::vector{
            queue::ReapedTurn{
                .queue_id = queue_id(2), .session_id = s1, .user_message_id = message_id(2)},
            queue::ReapedTurn{
                .queue_id = queue_id(3), .session_id = s1, .user_message_id = message_id(3)},
            queue::ReapedTurn{
                .queue_id = queue_id(4), .session_id = s2, .user_message_id = message_id(4)},
        });

  using State = std::tuple<std::string, std::int32_t, bool, std::optional<std::string>>;
  const auto states = co_await fetch<State>(
      pool, "SELECT status, attempts, claimed_at IS NOT NULL, last_error FROM "
            "engine.chat_turn_queue ORDER BY id");
  const std::string stale = "stale claim: worker died mid-turn";
  CHECK(states == std::vector{
                      State{"pending", 1, false, stale},
                      State{"failed", 3, true, stale},
                      State{"failed", 3, true, stale},
                      State{"failed", 3, true, stale},
                      State{"claimed", 3, true, std::nullopt},
                  });
  // One notice for each failed turn, in its own session and bound to its driving message; both
  // sessions bumped, no other.
  using Notice = std::tuple<Uuid, std::string, std::optional<Uuid>>;
  const auto notices = co_await fetch<Notice>(
      pool, "SELECT session_id, content, user_message_id FROM engine.chat_messages WHERE role = "
            "'system_error' ORDER BY user_message_id");
  CHECK(notices == std::vector{Notice{s1, "sorry", message_id(2)},
                               Notice{s1, "sorry", message_id(3)},
                               Notice{s2, "sorry", message_id(4)}});
  const auto bumped = co_await fetch<std::tuple<Uuid>>(
      pool, "SELECT id FROM engine.chat_sessions WHERE last_active_at > '2026-01-01T00:00:00Z' "
            "ORDER BY id");
  CHECK(bumped == std::vector{std::tuple<Uuid>{s1}, std::tuple<Uuid>{s2}});

  const auto again = (co_await queue::reap_stale(pool, seconds(60), 3, "sorry")).value();
  CHECK(again.empty());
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

TEST_CASE("repo_chat_queue::enqueue_repeat_cap_and_conflict", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, enqueued_outcomes(database.url()));
}

TEST_CASE("repo_chat_queue::claim_next_order_and_release", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, claims(database.url()));
}

TEST_CASE("repo_chat_queue::claim_next_never_gives_a_row_twice", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, concurrent_claims(database.url()));
}

TEST_CASE("repo_chat_queue::reap_stale_by_attempts", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, reaps(database.url()));
}
