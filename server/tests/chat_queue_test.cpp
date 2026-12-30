// SPDX-License-Identifier: MIT
// The chat-queue worker: a queued turn driven from its rows, the ladder of its attempts, the turns
// it does not drive, the stale claims it reaps, and its wakes.
#include "pipeline/chat_queue.hpp"

#include "app_state.hpp"
#include "config/env.hpp"
#include "pipeline/notify.hpp"
#include "pipeline/semaphore.hpp"
#include "support/filter_turn.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"

#include "eros/core/json.hpp"
#include "eros/store/repo/chat_queue.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace chat_queue = eros::server::pipeline::chat_queue;
using eros::core::Value;
using eros::server::AppState;
using eros::server::config::Env;
using eros::server::pipeline::Semaphore;
using eros::server::testing::answers_nothing;
using eros::server::testing::FilterTurn;
using eros::server::testing::kOneModel;
using eros::server::testing::rule_for;
using eros::server::testing::script;
using eros::server::testing::slow_write;
using eros::server::testing::streams;
using eros::server::testing::until_a_slow_write;
using eros::store::testing::id;
using eros::store::testing::run_script;

std::string uid(std::string_view tail) {
  return std::format("00000000-0000-0000-0000-0000000000{}", tail);
}

// SQL for a text session of the first persona.
std::string session(std::string_view tail) {
  return std::format("INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES "
                     "('{}', '{}', '{}', 'text');",
                     uid(tail), uid("c1"), uid("b1"));
}

// SQL for the queue row `...f<n>` of the message `...e<n>` of `session`. `more` is what follows
// the ids: status, attempts, claimed_at and params.
std::string queued(char n, std::string_view session,
                   std::string_view more = "'pending', 0, NULL, NULL") {
  return std::format(
      "INSERT INTO engine.chat_turn_queue (id, session_id, user_message_id, user_id, "
      "status, attempts, claimed_at, params) VALUES ('{}', '{}', '{}', '{}', {});",
      uid(std::format("f{}", n)), uid(session), uid(std::format("e{}", n)), uid("c1"), more);
}

// SQL for the user message `...e<n>` of `session`, sent just now.
std::string message(char n, std::string_view session) {
  return std::format("INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES "
                     "('{}', '{}', 'user', 'message {}');",
                     uid(std::format("e{}", n)), uid(session), n);
}

// SQL for a stored reply to the message `...e<n>` of `...d1`.
std::string reply_to(char n) {
  return std::format(
      "INSERT INTO engine.chat_messages (session_id, role, content, user_message_id) "
      "VALUES ('{}', 'assistant', 'here', '{}');",
      uid("d1"), uid(std::format("e{}", n)));
}

// What a claim looks like after `seconds`, on its attempt `attempts`.
std::string claimed(int attempts, int seconds) {
  return std::format("'claimed', {}, now() - make_interval(secs => {}), NULL", attempts, seconds);
}

// Five messages of five sessions, `...d3` to `...d7`, each queued.
std::string five_sessions() {
  std::string sql;
  for (const char n : {'3', '4', '5', '6', '7'}) {
    const std::string in = std::format("d{}", n);
    sql += session(in) + message(n, in) + queued(n, in);
  }
  return sql;
}

// `turn`'s state with its queue configured by `change`.
AppState with_queue(const FilterTurn& turn,
                    const std::function<void(eros::server::config::ChatQueueConfig&)>& change) {
  AppState state = turn.state();
  auto env = std::make_shared<Env>(*state.config);
  change(env->chat_queue);
  state.config = std::move(env);
  return state;
}

Value replies() { return script({streams("fake/primary", {{.text = "good evening"}})}); }

// One pass of a worker that may run `permits` turns at once.
std::size_t pass(FilterTurn& turn, const AppState& state, std::size_t permits = 4) {
  const auto claimed =
      turn.run(chat_queue::drain_once(state, Semaphore(turn.io().get_executor(), permits)));
  REQUIRE(claimed.has_value());
  return claimed.value_or(0);
}

// Every queue row as `n:status:attempts:error`, in the order of their ids.
constexpr const char* kRows =
    "SELECT string_agg(concat_ws(':', right(id::text, 1), status, attempts, last_error), ' ' "
    "ORDER BY id) FROM engine.chat_turn_queue";
constexpr const char* kClaims =
    "SELECT count(*)::text FROM engine.chat_turn_queue WHERE status = 'claimed'";
// How many replies each message has, in the order of the messages.
constexpr const char* kReplies =
    "SELECT COALESCE(string_agg(right(user_message_id::text, 1), ',' ORDER BY user_message_id), "
    "'') FROM engine.chat_messages WHERE role = 'assistant'";
constexpr const char* kNotices =
    "SELECT COALESCE(string_agg(right(user_message_id::text, 1) || ':' || content, ',' ORDER BY "
    "user_message_id), '') FROM engine.chat_messages WHERE role = 'system_error'";

// The worker, run beside the test until this goes.
class Worker {
public:
  Worker(FilterTurn& turn, const AppState& state)
      : turn_(turn),
        done_(asio::co_spawn(turn.io(), chat_queue::worker(state),
                             asio::bind_cancellation_slot(cancel_.slot(), asio::use_future))) {}
  Worker(const Worker&) = delete;
  Worker& operator=(const Worker&) = delete;
  Worker(Worker&&) = delete;
  Worker& operator=(Worker&&) = delete;
  // A failure of the context ends the test program. NOLINTNEXTLINE(bugprone-exception-escape)
  ~Worker() {
    cancel_.emit(asio::cancellation_type::terminal);
    while (done_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
      turn_.io().run_one();
    }
  }

private:
  FilterTurn& turn_;
  asio::cancellation_signal cancel_;
  std::future<void> done_;
};

} // namespace

TEST_CASE("chat_queue::a_queued_turn_is_served_from_its_rows", "[db]") {
  const std::string params =
      R"({"prompt_traits":[{"tag":"mood","text":"speak in riddles"}],"tier":"gold",)"
      R"("outfit":"红色旗袍","reply_to_message_id":"00000000-0000-0000-0000-0000000000e9",)"
      R"("memory_scope":"none","image":null})";
  FilterTurn turn(replies(), kOneModel,
                  std::format("INSERT INTO engine.chat_messages (id, session_id, role, content, "
                              "sent_at) VALUES ('{}', '{}', 'assistant', 'the harbour at dusk', "
                              "now() - interval '3 days');",
                              uid("e9"), uid("d1")) +
                      queued('1', "d1", std::format("'pending', 0, NULL, '{}'", params)));
  CHECK(pass(turn, turn.state()) == 1);
  turn.until(kClaims, "0");
  CHECK(turn.text(kRows) == "1:done:1");
  CHECK(turn.text(std::format("SELECT concat_ws('|', content, metadata->>'tier') FROM "
                              "engine.chat_messages WHERE user_message_id = '{}'",
                              uid("e1"))) == "good evening|gold");
  const Value request = turn.provider().requests().at(0);
  CHECK(request["body"]["model"] == "fake/primary");
  const std::string asked = request["body"]["messages"].dump();
  CAPTURE(asked);
  CHECK(asked.contains("- 此刻的穿着：红色旗袍"));
  CHECK(asked.contains("speak in riddles"));
  CHECK(asked.contains("the harbour at dusk"));
  CHECK(pass(turn, turn.state()) == 0);
}

TEST_CASE("chat_queue::unreadable_params_make_a_plain_turn", "[db]") {
  FilterTurn turn(replies(), kOneModel, queued('1', "d1", R"('pending', 0, NULL, '{"tier":7}')"));
  CHECK(pass(turn, turn.state()) == 1);
  turn.until(kClaims, "0");
  CHECK(turn.text(kRows) == "1:done:1");
  CHECK(turn.text(kReplies) == "1");
  CHECK(turn.logged().contains(std::format(
      " WARN eros_engine_cpp::pipeline::chat_queue: chat-queue: unreadable params blob, "
      "driving as a plain turn: invalid type: integer `7`, expected a string "
      "queue_id={}\n",
      uid("f1"))));
}

TEST_CASE("chat_queue::an_answered_message_is_not_driven_again", "[db]") {
  const std::string answered = reply_to('1');
  const std::string ghosted = std::format(
      "UPDATE engine.chat_messages SET ghost_decision = true WHERE id = '{}';", uid("e1"));
  for (const std::string& served : {answered, ghosted}) {
    CAPTURE(served);
    FilterTurn turn(replies(), kOneModel, queued('1', "d1") + served);
    CHECK(pass(turn, turn.state()) == 1);
    turn.until(kClaims, "0");
    CHECK(turn.text(kRows) == "1:done:1");
    CHECK(turn.asked().empty());
    CHECK(turn.logged().contains(std::format(
        " INFO eros_engine_cpp::pipeline::chat_queue: chat-queue: turn already answered — skipping "
        "re-drive queue_id={} user_message_id={}\n",
        uid("f1"), uid("e1"))));
  }
}

TEST_CASE("chat_queue::what_no_attempt_could_serve_fails_at_once", "[db]") {
  FilterTurn turn(
      replies(), kOneModel,
      // A BYOK turn whose key went with its request, and one the platform's models may answer.
      queued('1', "d1", R"('pending', 0, NULL, '{"byok":{"fallback_to_platform":false}}')") +
          session("d3") + message('3', "d3") +
          queued('3', "d3", R"('pending', 0, NULL, '{"byok":{"fallback_to_platform":true}}')") +
          // A group's turn.
          std::format("INSERT INTO engine.chat_sessions (id, user_id, channel) VALUES ('{}', '{}', "
                      "'group');",
                      uid("d4"), uid("c1")) +
          message('4', "d4") + queued('4', "d4") +
          // A turn on a sealed character, left by a process that ended: its card went with it.
          std::format("INSERT INTO engine.persona_instances (id, owner_uid, byoc_key) VALUES "
                      "('{0}', '{1}', decode(repeat('ab', 32), 'hex')); INSERT INTO "
                      "engine.chat_sessions (id, user_id, instance_id, channel) VALUES ('{2}', "
                      "'{1}', '{0}', 'text');",
                      uid("b5"), uid("c1"), uid("d5")) +
          message('5', "d5") + queued('5', "d5", claimed(1, 601)));
  CHECK(pass(turn, turn.state()) == 4);
  turn.until(kClaims, "0");
  CHECK(turn.text(kRows) == "1:failed:1:byok_unavailable 3:done:1 "
                            "4:failed:1:group_turn_not_redriven 5:failed:2:byoc_unavailable");
  CHECK(turn.text(kReplies) == "3");
  CHECK(turn.text(kNotices) == "1:AI 回复失败，请稍后再试,4:AI 回复失败，请稍后再试,"
                               "5:AI 回复失败，请稍后再试");
}

TEST_CASE("chat_queue::a_failing_turn_is_given_up_after_its_attempts", "[db]") {
  FilterTurn turn(replies(), kOneModel,
                  queued('1', "d1") + "UPDATE engine.persona_instances SET status = 'archived';");
  const AppState state = with_queue(turn, [](auto& cfg) { cfg.max_attempts = 2; });
  // With one permit a pass takes the turn once. With more it can meet it again, released.
  CHECK(pass(turn, state, 1) == 1);
  turn.until(kClaims, "0");
  CHECK(turn.text(kRows) == "1:pending:1:persona instance not found");
  CHECK(turn.text(kNotices).empty());
  CHECK(pass(turn, state, 1) == 1);
  turn.until(kClaims, "0");
  CHECK(turn.text(kRows) == "1:failed:2:persona instance not found");
  CHECK(turn.text(kNotices) == "1:AI 回复失败，请稍后再试");
  CHECK(pass(turn, state) == 0);
}

TEST_CASE("chat_queue::settle_turn_by_outcome_mode_and_attempts", "[db]") {
  using chat_queue::SettleMode;
  using chat_queue::TurnOutcome;
  struct Case {
    TurnOutcome outcome;
    SettleMode mode;
    std::int32_t attempts;
    bool answered;
    std::string_view row;
  };
  const TurnOutcome failed{.failure = "boom"};
  const TurnOutcome unservable{.failure = "boom", .unservable = true};
  const std::vector<Case> cases{
      {
          .outcome = TurnOutcome(),
          .mode = SettleMode::Ladder,
          .attempts = 1,
          .answered = false,
          .row = "1:done:1",
      },
      {
          .outcome = failed,
          .mode = SettleMode::Ladder,
          .attempts = 2,
          .answered = false,
          .row = "1:pending:1:boom",
      },
      {
          .outcome = failed,
          .mode = SettleMode::Ladder,
          .attempts = 2,
          .answered = true,
          .row = "1:pending:1:boom",
      },
      {
          .outcome = failed,
          .mode = SettleMode::Ladder,
          .attempts = 3,
          .answered = false,
          .row = "1:failed:1:boom",
      },
      // A reply that was stored before the turn ran out of time.
      {
          .outcome = failed,
          .mode = SettleMode::Ladder,
          .attempts = 3,
          .answered = true,
          .row = "1:done:1",
      },
      {
          .outcome = failed,
          .mode = SettleMode::TerminalOnFailure,
          .attempts = 1,
          .answered = false,
          .row = "1:failed:1:boom",
      },
      {
          .outcome = failed,
          .mode = SettleMode::TerminalOnFailure,
          .attempts = 1,
          .answered = true,
          .row = "1:done:1",
      },
      {
          .outcome = unservable,
          .mode = SettleMode::Ladder,
          .attempts = 1,
          .answered = false,
          .row = "1:failed:1:boom",
      },
      {
          .outcome = unservable,
          .mode = SettleMode::Ladder,
          .attempts = 1,
          .answered = true,
          .row = "1:failed:1:boom",
      },
  };
  FilterTurn turn(replies(), kOneModel);
  for (const Case& c : cases) {
    CAPTURE(c.attempts, c.answered, c.row);
    turn.run(run_script(turn.pool(),
                        "DELETE FROM engine.chat_turn_queue; DELETE FROM engine.chat_messages "
                        "WHERE role <> 'user';" +
                            queued('1', "d1", claimed(1, 0)) +
                            (c.answered ? reply_to('1') : std::string())));
    turn.run(chat_queue::settle_turn(turn.state(),
                                     {
                                         .queue_id = id(uid("f1")),
                                         .session_id = id(uid("d1")),
                                         .user_message_id = id(uid("e1")),
                                         .user_id = id(uid("c1")),
                                         .attempts = c.attempts,
                                         .params = std::nullopt,
                                     },
                                     c.outcome, c.mode));
    CHECK(turn.text(kRows) == c.row);
    CHECK(turn.text(kNotices) == (c.row.contains("failed") ? "1:AI 回复失败，请稍后再试" : ""));
  }
}

// A body that starts with a byte order mark makes the provider client throw where the crate
// upstream parses it with panics.
TEST_CASE("chat_queue::a_turn_that_throws_ends_alone", "[db]") {
  Value broken =
      rule_for("fake/primary", Value::parse(R"({"chunks":[{"b64":"77u/ZGF0YTogW0RPTkVdCgo="}]})"));
  broken["times"] = 1;
  FilterTurn turn(
      script({broken, streams("fake/primary", {{.text = "good evening"}})}), kOneModel,
      session("d3") + message('3', "d3") + queued('3', "d3") +
          "UPDATE engine.chat_turn_queue SET created_at = now() + interval '1 minute';" +
          queued('1', "d1"));
  Semaphore permits(turn.io().get_executor(), 1);
  const auto drained = [&] { return turn.run(chat_queue::drain_once(turn.state(), permits)); };
  // One permit, so one turn; it gives the permit back though it settles nothing.
  CHECK(drained() == 1U);
  for (int i = 0; i < 1000; ++i) {
    if (const auto permit = permits.try_acquire()) {
      break;
    }
    turn.io().run_for(std::chrono::milliseconds(10));
  }
  CHECK(turn.text(kRows) == "1:claimed:1 3:pending:0");
  CHECK(drained() == 1U);
  turn.until("SELECT status FROM engine.chat_turn_queue WHERE id = '" + uid("f3") + "'", "done");
  CHECK(turn.text(kRows) == "1:claimed:1 3:done:1");
  // Its claim is stale once it could no longer be generating, and it has another attempt.
  turn.run(run_script(turn.pool(), "UPDATE engine.chat_turn_queue SET claimed_at = claimed_at - "
                                   "interval '601 seconds'"));
  CHECK(drained() == 1U);
  turn.until(kClaims, "0");
  CHECK(turn.text(kRows) == "1:done:2:stale claim: worker died mid-turn 3:done:1");
  CHECK(turn.text(kReplies) == "1,3");
}

TEST_CASE("chat_queue::a_turn_out_of_time_goes_back_to_the_queue", "[db]") {
  Value stalls = answers_nothing("fake/primary", "stall");
  stalls["times"] = 1;
  FilterTurn turn(script({stalls, streams("fake/primary", {{.text = "good evening"}})}), kOneModel,
                  queued('1', "d1"));
  const AppState state =
      with_queue(turn, [](auto& cfg) { cfg.generation_timeout = std::chrono::seconds(1); });
  CHECK(pass(turn, state) == 1);
  turn.until(kClaims, "0");
  CHECK(turn.text(kRows) == "1:pending:1:generation timeout");
  CHECK(turn.text(kReplies).empty());
  // The next attempt keeps the error of the last.
  CHECK(pass(turn, turn.state()) == 1);
  turn.until(kClaims, "0");
  CHECK(turn.text(kRows) == "1:done:2:generation timeout");
}

TEST_CASE("chat_queue::stale_claims_are_reaped_before_anything_is_claimed", "[db]") {
  std::string sql = queued('1', "d1", claimed(3, 601));
  for (const auto& [n, attempts, seconds] :
       {std::tuple{'3', 1, 601}, std::tuple{'4', 3, 590}, std::tuple{'5', 1, 590}}) {
    const std::string in = std::format("d{}", n);
    sql += session(in) + message(n, in) + queued(n, in, claimed(attempts, seconds));
  }
  FilterTurn turn(replies(), kOneModel, sql);
  // The defaults: 300 seconds to generate and 300 more.
  CHECK(pass(turn, turn.state()) == 1);
  turn.until("SELECT status FROM engine.chat_turn_queue WHERE id = '" + uid("f3") + "'", "done");
  CHECK(turn.text(kRows) == "1:failed:3:stale claim: worker died mid-turn 3:done:2:stale claim: "
                            "worker died mid-turn 4:claimed:3 5:claimed:1");
  CHECK(turn.text(kNotices) == "1:AI 回复失败，请稍后再试");
  CHECK(turn.logged().contains(std::format(
      " WARN eros_engine_cpp::pipeline::chat_queue: chat-queue: stale exhausted claim reaped to "
      "failed queue_id={} session_id={}\n",
      uid("f1"), uid("d1"))));
}

// The turn's row goes `done` while a worker's reap waits for it: the claim is no longer one.
TEST_CASE("chat_queue::a_turn_that_settles_is_not_reaped", "[db]") {
  FilterTurn turn(replies(), kOneModel,
                  queued('1', "d1", claimed(3, 601)) +
                      slow_write("UPDATE", "engine.chat_turn_queue", "NEW.status = 'done'"));
  auto settled = asio::co_spawn(turn.io(),
                                chat_queue::settle_turn(turn.state(),
                                                        {
                                                            .queue_id = id(uid("f1")),
                                                            .session_id = id(uid("d1")),
                                                            .user_message_id = id(uid("e1")),
                                                            .user_id = id(uid("c1")),
                                                            .attempts = 3,
                                                            .params = std::nullopt,
                                                        },
                                                        chat_queue::TurnOutcome(),
                                                        chat_queue::SettleMode::Ladder),
                                asio::use_future);
  turn.run(until_a_slow_write(turn.pool()));
  CHECK(pass(turn, turn.state()) == 0);
  CHECK(settled.wait_for(std::chrono::seconds(0)) == std::future_status::ready);
  CHECK(turn.text(kRows) == "1:done:3");
  CHECK(turn.text(kNotices).empty());
}

// As two processes over one database drain it.
TEST_CASE("chat_queue::two_workers_drive_each_turn_once", "[db]") {
  FilterTurn turn(replies(), kOneModel, five_sessions());
  const auto drain = [&] {
    return asio::co_spawn(
        turn.io(), chat_queue::drain_once(turn.state(), Semaphore(turn.io().get_executor(), 5)),
        asio::use_future);
  };
  auto one = drain();
  auto other = drain();
  turn.until("SELECT count(*)::text FROM engine.chat_turn_queue WHERE status = 'done'", "5");
  CHECK(one.get().value_or(0) + other.get().value_or(0) == 5);
  CHECK(turn.text(kRows) == "3:done:1 4:done:1 5:done:1 6:done:1 7:done:1");
  CHECK(turn.text(kReplies) == "3,4,5,6,7");
}

// With an hour between ticks only wakes are left: one permit, five sessions, and one of them with
// a second turn, which waits for the first.
TEST_CASE("chat_queue::the_worker_goes_on_from_wake_to_wake", "[db]") {
  FilterTurn turn(replies(), kOneModel);
  const AppState state = with_queue(turn, [](auto& cfg) {
    cfg.tick = std::chrono::hours(1);
    cfg.concurrency = 1;
  });
  const Worker worker(turn, state);
  // The first tick is due at once, and finds nothing.
  turn.io().run_for(std::chrono::milliseconds(200));
  turn.run(run_script(turn.pool(), queued('1', "d1") + five_sessions() + message('8', "d3") +
                                       queued('8', "d3")));
  state.chat_queue_notify->notify_one();
  turn.until("SELECT count(*)::text FROM engine.chat_turn_queue WHERE status = 'done'", "7");
  CHECK(turn.text(kReplies) == "1,3,4,5,6,7,8");
  CHECK(turn.logged().contains(
      " INFO eros_engine_cpp::pipeline::chat_queue: chat-queue worker starting "
      "cfg=ChatQueueConfig { disabled: false, tick: 3600s, concurrency: 1, claim_stale: 300s, "
      "max_attempts: 3, pending_cap: 20, generation_timeout: 300s }\n"));
}

TEST_CASE("chat_queue::the_worker_outlives_a_failed_pass", "[db]") {
  FilterTurn turn(replies(), kOneModel,
                  queued('1', "d1") + "ALTER TABLE engine.chat_turn_queue RENAME TO hidden;");
  const AppState state = with_queue(turn, [](auto& cfg) { cfg.tick = std::chrono::hours(1); });
  const Worker worker(turn, state);
  for (int i = 0; i < 1000 && !turn.logged().contains("drain failed"); ++i) {
    turn.io().run_for(std::chrono::milliseconds(10));
  }
  CHECK(turn.logged().contains(" WARN eros_engine_cpp::pipeline::chat_queue: chat-queue drain "
                               "failed: error returned from database: relation "
                               "\"engine.chat_turn_queue\" does not exist\n"));
  turn.run(run_script(turn.pool(), "ALTER TABLE engine.hidden RENAME TO chat_turn_queue"));
  state.chat_queue_notify->notify_one();
  turn.until("SELECT status FROM engine.chat_turn_queue", "done");
}
