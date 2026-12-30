// SPDX-License-Identifier: MIT
#include "eros/store/repo/chat_action.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/events.hpp"
#include "eros/store/repo/journal.hpp"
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
#include <vector>

// Assertions never hold a `co_await`: GCC 14 keeps the awaited result of an assertion's operand
// past its lifetime. Each result is awaited into a local first.

namespace {

namespace asio = boost::asio;
namespace chat = eros::store::repo::chat;
namespace events = eros::store::repo::events;
namespace journal = eros::store::repo::journal;
using eros::core::ActionResponse;
using eros::core::EventKind;
using eros::core::NaiveDate;
using eros::core::StatusAsk;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::finished;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;
using eros::store::testing::until_waiting;
using Text = std::optional<std::string>;

// The message `...00NN`.
Uuid m(int n) { return id(std::format("00000000-0000-0000-0000-{:012}", n)); }
Uuid B1() { return id("00000000-0000-0000-0000-0000000000b1"); }
Uuid D1() { return id("00000000-0000-0000-0000-0000000000d1"); }

// The user's message `n` in `...d1`, with `action` (JSON) beside another key.
std::string action_sql(int n, std::string_view action) {
  return std::format("INSERT INTO engine.chat_messages (id, session_id, role, content, metadata) "
                     "VALUES ('{}', '00000000-0000-0000-0000-0000000000d1', 'user', '', "
                     "jsonb_build_object('tier', 'gold', 'action', '{}'::jsonb));",
                     m(n).to_string(), action);
}

// `...d1`'s affinity row, both chemistry axes at `chemistry`.
std::string affinity_sql(std::string_view status, double chemistry) {
  return std::format("DELETE FROM engine.companion_affinity;"
                     "INSERT INTO engine.companion_affinity (session_id, user_id, instance_id, "
                     "relationship_status, intimacy, tension) VALUES "
                     "('00000000-0000-0000-0000-0000000000d1', "
                     "'00000000-0000-0000-0000-0000000000c1', "
                     "'00000000-0000-0000-0000-0000000000b1', '{0}', {1}, {1});",
                     status, chemistry);
}

// An event row of `...b1` in `...d1`, its key the kind.
std::string event_sql(std::string_view kind, std::string_view started, std::string_view ends) {
  return std::format("INSERT INTO engine.persona_events (instance_id, session_id, event_key, kind, "
                     "started_at, ends_at) VALUES ('00000000-0000-0000-0000-0000000000b1', "
                     "'00000000-0000-0000-0000-0000000000d1', '{0}', '{0}', '{1}', '{2}');",
                     kind, started, ends);
}

events::NewEvent together(std::string key, EventKind kind, std::string_view from,
                          std::string_view to) {
  return {
      .instance_id = B1(),
      .session_id = D1(),
      .event_key = std::move(key),
      .kind = kind,
      .started_at = at(from),
      .ends_at = at(to),
  };
}

chat::ActionStatusAsk asks(StatusAsk ask) {
  return {.session_id = D1(), .ask = ask, .tuning = eros::core::AffinityTuning()};
}

// The answer to message `n`, which must be written; whether chemistry fell.
asio::awaitable<bool> answer(Pool pool, int n, ActionResponse response,
                             std::optional<events::NewEvent> place = std::nullopt,
                             std::optional<chat::ActionStatusAsk> relationship = std::nullopt) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto fell = co_await chat::set_action_response(
      std::move(pool), m(n), response, B1(), std::nullopt, std::move(place), relationship);
  INFO((fell ? std::string() : to_string(fell.error())));
  REQUIRE(fell.has_value());
  co_return *fell;
}

asio::awaitable<Text> response_of(Pool pool, int n) {
  return scalar<Text>(std::move(pool), std::format("SELECT metadata #>> '{{action,response}}' FROM "
                                                   "engine.chat_messages WHERE id = '{}'",
                                                   m(n).to_string()));
}

// Every item, one a line.
asio::awaitable<Text> items(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await scalar<Text>(
      std::move(pool), "SELECT string_agg(concat_ws('|', instance_id, kind, name, source, "
                       "user_message_id), E'\\n' ORDER BY created_at) FROM "
                       "engine.persona_instance_items");
}

// Every journal row, one a line, in the order they were written.
asio::awaitable<Text> journal_rows(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await scalar<Text>(
      std::move(pool), "SELECT string_agg(concat_ws('|', dedup_key, kind, summary, message_id), "
                       "E'\\n' ORDER BY created_at, id) FROM engine.relationship_journal WHERE "
                       "instance_id = '00000000-0000-0000-0000-0000000000b1'");
}

// Every event, one a line: key, kind, start, end and message.
asio::awaitable<Text> event_rows(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await scalar<Text>(
      std::move(pool), "SELECT string_agg(concat_ws('|', event_key, kind, "
                       "to_char(started_at AT TIME ZONE 'UTC', 'DD HH24:MI'), "
                       "to_char(ends_at AT TIME ZONE 'UTC', 'DD HH24:MI'), message_id), E'\\n' "
                       "ORDER BY started_at, event_key) FROM engine.persona_events");
}

// Status, whether a cold war is on, the two chemistry axes.
using Standing = std::tuple<std::string, bool, double, double>;
asio::awaitable<Standing> standing(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await row<Standing>(std::move(pool),
                                   "SELECT relationship_status, cold_war_since IS NOT NULL, "
                                   "intimacy, tension FROM engine.companion_affinity");
}

// The `relationship` events that name message `n`.
asio::awaitable<std::int64_t> moves_by(Pool pool, int n) {
  return scalar<std::int64_t>(std::move(pool),
                              std::format("SELECT count(*) FROM engine.companion_affinity_events "
                                          "WHERE event_type = 'relationship' AND "
                                          "user_message_id = '{}'",
                                          m(n).to_string()));
}

asio::awaitable<void> break_ups(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  struct Case {
    double chemistry;
    ActionResponse response;
    bool asks;
    bool fell;
    Standing after;
    std::int64_t moves;
  };
  const std::vector<Case> cases{
      {
          .chemistry = 0.7,
          .response = ActionResponse::Accept,
          .asks = true,
          .fell = true,
          .after = {"ex", false, -0.075, -0.075},
          .moves = 1,
      },
      {
          .chemistry = 0.1,
          .response = ActionResponse::Accept,
          .asks = true,
          .fell = false,
          .after = {"ex", false, -0.075, -0.075},
          .moves = 1,
      },
      {
          .chemistry = -0.2,
          .response = ActionResponse::Accept,
          .asks = true,
          .fell = false,
          .after = {"ex", false, -0.2, -0.2},
          .moves = 1,
      },
      // Refused: the status stays and a cold war starts.
      {
          .chemistry = 0.7,
          .response = ActionResponse::Refuse,
          .asks = true,
          .fell = false,
          .after = {"dating", true, 0.7, 0.7},
          .moves = 1,
      },
      // The action puts no ask.
      {
          .chemistry = 0.7,
          .response = ActionResponse::Accept,
          .asks = false,
          .fell = false,
          .after = {"dating", false, 0.7, 0.7},
          .moves = 0,
      },
  };
  int n = 0;
  for (const Case& c : cases) {
    ++n;
    CAPTURE(n);
    co_await run_script(pool, affinity_sql("dating", c.chemistry) +
                                  action_sql(n, R"({"type": "break_up"})"));
    const bool fell =
        co_await answer(pool, n, c.response, std::nullopt,
                        c.asks ? std::optional(asks(StatusAsk::BreakUp)) : std::nullopt);
    CHECK(fell == c.fell);
    const Standing after = co_await standing(pool);
    CHECK(after == c.after);
    const std::int64_t moves = co_await moves_by(pool, n);
    CHECK(moves == c.moves);
    const Text response = co_await response_of(pool, n);
    CHECK(response == as_str(c.response));
  }
}

asio::awaitable<void> expired_asks(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  struct Case {
    std::string_view status;
    StatusAsk ask;
    ActionResponse response;
  };
  const std::vector<Case> cases{
      {.status = "ex", .ask = StatusAsk::BreakUp, .response = ActionResponse::Accept},
      {.status = "none", .ask = StatusAsk::BreakUp, .response = ActionResponse::Refuse},
      {.status = "engaged", .ask = StatusAsk::Propose, .response = ActionResponse::Accept},
  };
  int n = 0;
  for (const Case& c : cases) {
    ++n;
    CAPTURE(n);
    co_await run_script(pool, affinity_sql(c.status, 0.7) + action_sql(n, R"({"type": "hug"})"));
    const bool fell = co_await answer(pool, n, c.response, std::nullopt, asks(c.ask));
    CHECK_FALSE(fell);
    const Standing after = co_await standing(pool);
    CHECK(after == Standing{std::string(c.status), false, 0.7, 0.7});
    const std::int64_t moves = co_await moves_by(pool, n);
    CHECK(moves == 0);
    const Text response = co_await response_of(pool, n);
    CHECK(response == as_str(c.response));
  }

  // A session without an affinity row: only the answer.
  co_await run_script(pool, "DELETE FROM engine.companion_affinity;" +
                                action_sql(9, R"({"type": "break_up"})"));
  const bool fell =
      co_await answer(pool, 9, ActionResponse::Accept, std::nullopt, asks(StatusAsk::BreakUp));
  CHECK_FALSE(fell);
  const Text response = co_await response_of(pool, 9);
  CHECK(response == "accept");
  const auto rows =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.companion_affinity");
  CHECK(rows == 0);
}

asio::awaitable<void> gifts(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(
      std::move(url), action_sql(1, R"({"type": "gift", "kind": "clothing", "name": "红色旗袍"})") +
                          action_sql(2, R"({"type": "kiss"})") +
                          action_sql(3, R"({"type": "gift", "kind": "shoes", "name": "高跟鞋"})") +
                          action_sql(4, R"({"type": "gift", "kind": "item"})"));

  // A re-driven turn accepts twice: one item.
  const std::string dress = "00000000-0000-0000-0000-0000000000b1|clothing|红色旗袍|gift|"
                            "00000000-0000-0000-0000-000000000001";
  for (int turn = 0; turn < 2; ++turn) {
    co_await answer(pool, 1, ActionResponse::Accept);
    const Text one = co_await items(pool);
    CHECK(one == dress);
  }
  const auto metadata = co_await scalar<Value>(
      pool, "SELECT metadata FROM engine.chat_messages WHERE id = '" + m(1).to_string() + "'");
  CHECK(metadata == Value{{"tier", "gold"},
                          {"action", Value{{"type", "gift"},
                                           {"kind", "clothing"},
                                           {"name", "红色旗袍"},
                                           {"response", "accept"}}}});

  // Not a gift, and gifts that name no item she can keep: the answer alone.
  for (const int n : {2, 3, 4}) {
    CAPTURE(n);
    co_await answer(pool, n, ActionResponse::Accept);
    const Text response = co_await response_of(pool, n);
    CHECK(response == "accept");
  }
  const Text still = co_await items(pool);
  CHECK(still == dress);

  // The second answer takes the item back.
  co_await answer(pool, 1, ActionResponse::Refuse);
  const Text none = co_await items(pool);
  CHECK(none == std::nullopt);
  const Text response = co_await response_of(pool, 1);
  CHECK(response == "refuse");
}

asio::awaitable<void> placed(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(
      std::move(url), event_sql("reading", "2026-11-20T11:50:00Z", "2026-11-20T12:50:00Z") +
                          event_sql("short_trip", "2026-11-20T02:00:00Z", "2026-11-21T22:00:00Z") +
                          action_sql(1, R"({"type": "shower_together"})") +
                          action_sql(2, R"({"type": "sauna_together"})"));

  // The incident under way ends there, the background goes on, and a second answer places nothing.
  const std::string background = "short_trip|short_trip|20 02:00|21 22:00\n";
  const std::string shower = background + "reading|reading|20 11:50|20 12:00\n"
                                          "k1|showering_together|20 12:00|20 12:30|"
                                          "00000000-0000-0000-0000-000000000001";
  co_await answer(
      pool, 1, ActionResponse::Accept,
      together("k1", EventKind::ShoweringTogether, "2026-11-20T12:00:00Z", "2026-11-20T12:30:00Z"));
  const Text once = co_await event_rows(pool);
  CHECK(once == shower);
  co_await answer(
      pool, 1, ActionResponse::Accept,
      together("k1", EventKind::ShoweringTogether, "2026-11-20T12:01:00Z", "2026-11-20T12:31:00Z"));
  const Text twice = co_await event_rows(pool);
  CHECK(twice == shower);

  // Refused, then accepted while a date is on: no event, and the answer is stored.
  const auto sauna = [] {
    return together("k2", EventKind::SaunaTogether, "2026-11-20T14:00:00Z", "2026-11-20T15:00:00Z");
  };
  co_await answer(pool, 2, ActionResponse::Refuse, sauna());
  const Text refused = co_await event_rows(pool);
  CHECK(refused == shower);
  const Text refusal = co_await response_of(pool, 2);
  CHECK(refusal == "refuse");
  co_await run_script(pool, event_sql("on_a_date", "2026-11-20T13:50:00Z", "2026-11-20T14:50:00Z"));
  co_await answer(pool, 2, ActionResponse::Accept, sauna());
  const Text dated = co_await event_rows(pool);
  CHECK(dated == shower + "\non_a_date|on_a_date|20 13:50|20 14:50");
  const Text acceptance = co_await response_of(pool, 2);
  CHECK(acceptance == "accept");
}

asio::awaitable<void> moments(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(
      std::move(url),
      action_sql(1, R"({"type": "give", "item": "alcohol", "name": "威士忌", "quantity": 2})") +
          action_sql(2, R"({"type": "give", "item": "food", "quantity": 1})") +
          action_sql(3, R"({"type": "tip", "amount_usd": 5.0})") +
          action_sql(4, R"({"type": "kiss"})") + action_sql(5, R"({"type": "kiss"})") +
          action_sql(6, R"({"type": "hug"})") +
          action_sql(7, R"({"type": "gift", "kind": "shoes", "name": "高跟鞋"})") +
          "INSERT INTO engine.chat_messages (id, session_id, role, content, metadata) VALUES "
          "('00000000-0000-0000-0000-000000000008', '00000000-0000-0000-0000-0000000000d1', "
          "'user', 'hi', '{\"tier\": \"gold\"}'), "
          "('00000000-0000-0000-0000-000000000009', '00000000-0000-0000-0000-0000000000d1', "
          "'user', 'hi', NULL);");

  // A refusal, a gesture the journal skips, a malformed gift, rows without an action and a message
  // that is not there leave nothing.
  using Answer = std::pair<int, ActionResponse>;
  for (const auto& [n, response] : {
           Answer{1, ActionResponse::Refuse},
           Answer{4, ActionResponse::Refuse},
           Answer{6, ActionResponse::Accept},
           Answer{7, ActionResponse::Accept},
           Answer{8, ActionResponse::Accept},
           Answer{9, ActionResponse::Accept},
           Answer{99, ActionResponse::Accept},
       }) {
    co_await answer(pool, n, response);
  }
  const Text nothing = co_await journal_rows(pool);
  CHECK(nothing == std::nullopt);
  const auto untouched = co_await scalar<Value>(
      pool, "SELECT metadata FROM engine.chat_messages WHERE id = '" + m(8).to_string() + "'");
  CHECK(untouched == Value{{"tier", "gold"}});

  // The first gift is accepted twice, and only the first accepted kiss counts.
  for (const int n : {1, 1, 2, 3}) {
    co_await answer(pool, n, ActionResponse::Accept);
  }
  const auto zone = eros::core::tz::Zone::from_name("Pacific/Kiritimati").value();
  const NaiveDate before = journal::local_date(eros::core::utc_now(), zone);
  const auto kissed = co_await chat::set_action_response(pool, m(4), ActionResponse::Accept, B1(),
                                                         zone, std::nullopt, std::nullopt);
  REQUIRE(kissed.has_value());
  const NaiveDate after = journal::local_date(eros::core::utc_now(), zone);
  co_await answer(pool, 5, ActionResponse::Accept);
  const Text written = co_await journal_rows(pool);
  CHECK(written == "gift:00000000-0000-0000-0000-000000000001|gift|用户送了你威士忌|"
                   "00000000-0000-0000-0000-000000000001\n"
                   "gift:00000000-0000-0000-0000-000000000002|gift|用户送了你一份礼物|"
                   "00000000-0000-0000-0000-000000000002\n"
                   "gift:00000000-0000-0000-0000-000000000003|gift|用户给了你打赏|"
                   "00000000-0000-0000-0000-000000000003\n"
                   "first_intimacy:real|first_intimacy|用户亲了你，你接受了|"
                   "00000000-0000-0000-0000-000000000004");
  const auto on = co_await scalar<NaiveDate>(
      pool, "SELECT occurred_on FROM engine.relationship_journal WHERE dedup_key = "
            "'first_intimacy:real'");
  CHECK((on == before || on == after));
}

// The journal row is the last write; an instance that is not there makes it fail.
asio::awaitable<void> failure(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(
      std::move(url), affinity_sql("dating", 0.7) +
                          action_sql(1, R"({"type": "gift", "kind": "item", "name": "摩托车"})"));
  const auto failed = co_await chat::set_action_response(
      pool, m(1), ActionResponse::Accept, id("00000000-0000-0000-0000-0000000000bf"), std::nullopt,
      together("k1", EventKind::ShoweringTogether, "2026-11-20T12:00:00Z", "2026-11-20T12:30:00Z"),
      asks(StatusAsk::BreakUp));
  CHECK_FALSE(failed.has_value());
  const Text response = co_await response_of(pool, 1);
  CHECK(response == std::nullopt);
  const Text item = co_await items(pool);
  CHECK(item == std::nullopt);
  const Text event = co_await event_rows(pool);
  CHECK(event == std::nullopt);
  const Standing after = co_await standing(pool);
  CHECK(after == Standing{"dating", false, 0.7, 0.7});
}

// Two accepts of message `n` at once, both held at a lock before either can finish. How many said
// chemistry fell.
asio::awaitable<int> accept_twice_at_once(Pool pool, int n, std::optional<events::NewEvent> place,
                                          std::optional<chat::ActionStatusAsk> relationship) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  auto holder = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*holder);
  REQUIRE(begun.has_value());
  const auto locked = co_await eros::store::execute_script(
      *holder,
      "SELECT 1 FROM engine.chat_messages WHERE id = '" + m(n).to_string() + "' FOR UPDATE");
  REQUIRE(locked.has_value());
  auto first = asio::co_spawn(
      executor, answer(pool, n, ActionResponse::Accept, place, relationship), asio::use_future);
  auto second = asio::co_spawn(
      executor, answer(pool, n, ActionResponse::Accept, place, relationship), asio::use_future);
  co_await until_waiting(pool, 2);
  const auto released = co_await eros::store::commit(*holder);
  REQUIRE(released.has_value());
  const bool first_fell = co_await finished(std::move(first));
  const bool second_fell = co_await finished(std::move(second));
  co_return (first_fell ? 1 : 0) + (second_fell ? 1 : 0);
}

asio::awaitable<void> at_once(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(
      std::move(url), affinity_sql("dating", 0.7) + action_sql(1, R"({"type": "break_up"})") +
                          action_sql(2, R"({"type": "shower_together"})") +
                          action_sql(3, R"({"type": "gift", "kind": "item", "name": "摩托车"})"));

  // The second reads the relationship the first left, from which the ask is no longer put.
  const int falls = co_await accept_twice_at_once(pool, 1, std::nullopt, asks(StatusAsk::BreakUp));
  CHECK(falls == 1);
  const Standing after = co_await standing(pool);
  CHECK(after == Standing{"ex", false, -0.075, -0.075});
  const std::int64_t moves = co_await moves_by(pool, 1);
  CHECK(moves == 1);

  co_await accept_twice_at_once(
      pool, 2,
      together("k1", EventKind::ShoweringTogether, "2026-11-20T12:00:00Z", "2026-11-20T12:30:00Z"),
      std::nullopt);
  const Text event = co_await event_rows(pool);
  CHECK(event == "k1|showering_together|20 12:00|20 12:30|00000000-0000-0000-0000-000000000002");

  co_await accept_twice_at_once(pool, 3, std::nullopt, std::nullopt);
  const Text item = co_await items(pool);
  CHECK(item == "00000000-0000-0000-0000-0000000000b1|item|摩托车|gift|"
                "00000000-0000-0000-0000-000000000003");
  const Text moment = co_await journal_rows(pool);
  CHECK(moment == "gift:00000000-0000-0000-0000-000000000003|gift|用户送了你摩托车|"
                  "00000000-0000-0000-0000-000000000003");
}

} // namespace

TEST_CASE("repo_chat_action::break_up_costs_chemistry_and_reports_the_fall", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, break_ups(database.url()));
}

TEST_CASE("repo_chat_action::expired_ask_moves_nothing", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, expired_asks(database.url()));
}

TEST_CASE("repo_chat_action::gift_item_follows_the_answer", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, gifts(database.url()));
}

TEST_CASE("repo_chat_action::together_event_placed_once", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, placed(database.url()));
}

TEST_CASE("repo_chat_action::accepted_moments_reach_the_journal", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, moments(database.url()));
}

TEST_CASE("repo_chat_action::failure_writes_nothing", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, failure(database.url()));
}

TEST_CASE("repo_chat_action::two_answers_at_once", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, at_once(database.url()));
}
