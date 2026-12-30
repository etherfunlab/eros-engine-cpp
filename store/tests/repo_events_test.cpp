// SPDX-License-Identifier: MIT
#include "eros/store/repo/events.hpp"

#include "eros/core/cycle.hpp"
#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/chat.hpp"
#include "support/background.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace chat = eros::store::repo::chat;
namespace events = eros::store::repo::events;
using eros::core::EventKind;
using eros::core::Timestamp;
using eros::core::Uuid;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::finish;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::start;
using eros::store::testing::TestDatabase;
using eros::store::testing::wait_for_lock_wait;

std::string wire(EventKind kind) { return std::string(as_str(kind)); }

// An event row of instance `...b1` in session `...d1`.
std::string event_sql(std::string_view event_id, EventKind kind, std::string_view started,
                      std::string_view ends, std::string_view message_id = "NULL",
                      std::string_view session = "'00000000-0000-0000-0000-0000000000d1'") {
  return std::format("INSERT INTO engine.persona_events (id, instance_id, session_id, event_key, "
                     "kind, started_at, ends_at, message_id) VALUES ('{}', "
                     "'00000000-0000-0000-0000-0000000000b1', {}, '{}', '{}', '{}', '{}', {});",
                     event_id, session, event_id, wire(kind), started, ends, message_id);
}

std::string message_sql(std::string_view message_id, std::string_view role, std::string_view sent,
                        std::string_view content = "x", bool ghost = false,
                        std::string_view metadata = "NULL") {
  return std::format("INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, "
                     "ghost_decision, metadata) VALUES ('{}', "
                     "'00000000-0000-0000-0000-0000000000d1', '{}', '{}', '{}', {}, {});",
                     message_id, role, content, sent, ghost ? "true" : "false", metadata);
}

asio::awaitable<void> current_and_recent(std::string url) {
  REQUIRE(slot(EventKind::TravelingTogether) == eros::core::Slot::Background);
  REQUIRE(slot(EventKind::PoliceEncounter) == eros::core::Slot::Foreground);
  REQUIRE(together_group(EventKind::CustomTogether).has_value());
  const std::string action =
      R"('{"action": {"type": "custom_together", "text": "stargazing", "response": "accept"}}')";
  const std::string seed =
      message_sql("00000000-0000-0000-0000-0000000000f1", "user", "2026-12-10T11:00:00Z", "x",
                  false, action) +
      event_sql("00000000-0000-0000-0000-0000000000e1", EventKind::TravelingTogether,
                "2026-12-10T08:00:00Z", "2026-12-10T20:00:00Z") +
      event_sql("00000000-0000-0000-0000-0000000000e2", EventKind::CustomTogether,
                "2026-12-10T11:00:00Z", "2026-12-10T13:00:00Z",
                "'00000000-0000-0000-0000-0000000000f1'") +
      event_sql("00000000-0000-0000-0000-0000000000e3", EventKind::PoliceEncounter,
                "2026-12-10T10:00:00Z", "2026-12-10T14:00:00Z") +
      message_sql("00000000-0000-0000-0000-0000000000f2", "assistant", "2026-12-09T12:00:00Z") +
      event_sql("00000000-0000-0000-0000-0000000000e4", EventKind::Period, "2026-12-09T12:00:00Z",
                "2026-12-14T12:00:00Z", "'00000000-0000-0000-0000-0000000000f2'") +
      event_sql("00000000-0000-0000-0000-0000000000e5", EventKind::PoliceEncounter,
                "2026-12-10T14:30:00Z", "2026-12-10T15:00:00Z");
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), seed);
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  const Uuid d1 = id("00000000-0000-0000-0000-0000000000d1");
  const Timestamp noon = at("2026-12-10T12:00:00Z");

  // At noon: the newest foreground under way is the custom together event, with its text.
  const auto now = co_await events::current(pool, b1, std::nullopt, noon, std::nullopt);
  REQUIRE(now.has_value());
  CHECK(now->at == noon);
  const events::EventRecord custom{
      .id = id("00000000-0000-0000-0000-0000000000e2"),
      .kind = EventKind::CustomTogether,
      .session_id = d1,
      .started_at = at("2026-12-10T11:00:00Z"),
      .ends_at = at("2026-12-10T13:00:00Z"),
      .message_id = id("00000000-0000-0000-0000-0000000000f1"),
      .text = "stargazing",
      .fkk = false,
  };
  CHECK(now->foreground == std::optional(custom));
  REQUIRE(now->background.has_value());
  CHECK(must(now->background).id == id("00000000-0000-0000-0000-0000000000e1"));
  CHECK(must(now->background).text == std::nullopt);
  CHECK(now->cycle == std::nullopt);
  CHECK(now->cycle_rows == eros::core::CycleRows{});

  // At the message's `sent_at`, 11:00, with a period: the cycle is read.
  const auto at_message =
      co_await events::current(pool, b1, id("00000000-0000-0000-0000-0000000000f1"),
                               at("2026-12-31T00:00:00Z"), eros::core::Health::Normal);
  REQUIRE(at_message.has_value());
  CHECK(at_message->at == at("2026-12-10T11:00:00Z"));
  CHECK(at_message->foreground == std::optional(custom));
  const eros::core::PastEvent period{
      .kind = EventKind::Period,
      .started_at = at("2026-12-09T12:00:00Z"),
      .ends_at = at("2026-12-14T12:00:00Z"),
  };
  CHECK(at_message->cycle_rows == eros::core::CycleRows{.period = period, .scare = std::nullopt});
  const auto state =
      eros::core::state(at_message->cycle_rows, eros::core::Health::Normal, at_message->at);
  REQUIRE(state.has_value());
  CHECK(at_message->cycle ==
        std::optional(events::CycleEvent{
            .kind = must(state).kind,
            .started_at = must(state).started_at,
            .ends_at = must(state).ends_at,
            .message_id = must(state).started_at == period.started_at
                              ? std::optional(id("00000000-0000-0000-0000-0000000000f2"))
                              : std::nullopt,
        }));

  // Nothing under way: the moment alone.
  const auto quiet = co_await events::current(pool, id("00000000-0000-0000-0000-0000000000b2"),
                                              std::nullopt, noon, eros::core::Health::Normal);
  REQUIRE(quiet.has_value());
  CHECK(*quiet == events::CurrentEvents::none(noon));

  // Newest first, from `since` on.
  const auto recent = co_await events::recent(pool, b1, at("2026-12-10T10:00:00Z"));
  REQUIRE(recent.has_value());
  std::vector<Uuid> ids;
  ids.reserve(recent->size());
  for (const auto& e : *recent) {
    ids.push_back(e.id);
  }
  CHECK(ids == std::vector<Uuid>{id("00000000-0000-0000-0000-0000000000e5"),
                                 id("00000000-0000-0000-0000-0000000000e2"),
                                 id("00000000-0000-0000-0000-0000000000e3")});
  CHECK(recent->at(1).text == std::nullopt);

  // A kind this build does not know reads as no event.
  co_await run_script(pool, "INSERT INTO engine.persona_events (instance_id, session_id, "
                            "event_key, kind, started_at, ends_at) VALUES "
                            "('00000000-0000-0000-0000-0000000000b1', "
                            "'00000000-0000-0000-0000-0000000000d1', 'k', 'unheard_of', "
                            "'2026-12-10T15:30:00Z', '2026-12-10T16:00:00Z')");
  const auto with_unknown = co_await events::recent(pool, b1, at("2026-12-10T10:00:00Z"));
  REQUIRE(with_unknown.has_value());
  CHECK(with_unknown->size() == 3);
}

asio::awaitable<void> ends_intimate(std::string url) {
  const std::string seed =
      message_sql("00000000-0000-0000-0000-0000000000f1", "user", "2026-12-10T11:00:00Z") +
      event_sql("00000000-0000-0000-0000-0000000000e1", EventKind::BathingTogether,
                "2026-12-10T10:00:00Z", "2026-12-10T13:00:00Z") +
      event_sql("00000000-0000-0000-0000-0000000000e2", EventKind::HavingSexTogether,
                "2026-12-10T11:30:00Z", "2026-12-10T13:00:00Z") +
      event_sql("00000000-0000-0000-0000-0000000000e3", EventKind::TravelingTogether,
                "2026-12-10T09:00:00Z", "2026-12-10T20:00:00Z");
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), seed);
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  const auto ended = co_await events::end_intimate_after_message(
      pool, b1, id("00000000-0000-0000-0000-0000000000f1"), at("2026-12-10T12:00:00Z"));
  REQUIRE(ended.has_value());
  CHECK(*ended == 1);
  const auto ends = co_await scalar<std::string>(
      pool, "SELECT string_agg(to_char(ends_at AT TIME ZONE 'UTC', 'HH24:MI'), ',' ORDER BY id) "
            "FROM engine.persona_events");
  CHECK(ends == "12:00,13:00,20:00");
  // An unknown message ends nothing.
  const auto none = co_await events::end_intimate_after_message(
      pool, b1, id("00000000-0000-0000-0000-0000000000f9"), at("2026-12-10T12:30:00Z"));
  REQUIRE(none.has_value());
  CHECK(*none == 0);
}

asio::awaitable<void> afters(std::string url) {
  const std::string seed =
      // An offline stretch 08:00–09:00 with a ghosted user row inside it.
      event_sql("00000000-0000-0000-0000-0000000000e1", EventKind::PoliceEncounter,
                "2026-12-10T08:00:00Z", "2026-12-10T09:00:00Z") +
      message_sql("00000000-0000-0000-0000-0000000000f1", "user", "2026-12-10T08:30:00Z", "hey",
                  true) +
      // A separation 06:00–07:00 an accepted choice points at; nobody wrote into it.
      event_sql("00000000-0000-0000-0000-0000000000e2", EventKind::TakingSpace,
                "2026-12-10T06:00:00Z", "2026-12-10T07:00:00Z") +
      "INSERT INTO engine.life_choices (session_id, kind, status, tier_gap, asked_at, "
      "resolved_at, event_id) VALUES ('00000000-0000-0000-0000-0000000000d1', 'ask_for_space', "
      "'accepted', 1, '2026-12-10T05:00:00Z', '2026-12-10T05:30:00Z', "
      "'00000000-0000-0000-0000-0000000000e2');" +
      // A scare 07:30–08:15 told in this session.
      event_sql("00000000-0000-0000-0000-0000000000e3", EventKind::PregnancyScare,
                "2026-12-10T07:30:00Z", "2026-12-10T08:15:00Z");
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), seed);
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  const Uuid d1 = id("00000000-0000-0000-0000-0000000000d1");
  const Timestamp t = at("2026-12-10T10:00:00Z");
  const std::vector<EventKind> police{EventKind::PoliceEncounter};
  const std::vector<EventKind> space{EventKind::TakingSpace};

  const auto offline = co_await events::unexplained_offline(pool, d1, b1, t, police);
  REQUIRE(offline.has_value());
  REQUIRE(offline->has_value());
  CHECK(must(*offline).id == id("00000000-0000-0000-0000-0000000000e1"));
  CHECK(must(*offline).past() == eros::core::PastEvent{EventKind::PoliceEncounter,
                                                       at("2026-12-10T08:00:00Z"),
                                                       at("2026-12-10T09:00:00Z")});
  const auto not_offline = co_await events::unexplained_offline(pool, d1, b1, t, space);
  REQUIRE(not_offline.has_value());
  CHECK(*not_offline == std::nullopt);

  const auto separation = co_await events::unreturned_separation(pool, d1, b1, t);
  REQUIRE(separation.has_value());
  REQUIRE(separation->has_value());
  CHECK(must(*separation).first.id == id("00000000-0000-0000-0000-0000000000e2"));
  CHECK_FALSE(must(*separation).second);

  const auto scare = co_await events::unresolved_scare(pool, d1, b1, t);
  REQUIRE(scare.has_value());
  REQUIRE(scare->has_value());
  CHECK(must(*scare).id == id("00000000-0000-0000-0000-0000000000e3"));

  // Her line with text after them explains them all; a blank one would not.
  co_await run_script(pool, message_sql("00000000-0000-0000-0000-0000000000f2", "assistant",
                                        "2026-12-10T09:30:00Z", "back"));
  const auto explained = co_await events::unexplained_offline(pool, d1, b1, t, police);
  REQUIRE(explained.has_value());
  CHECK(*explained == std::nullopt);
  const auto returned = co_await events::unreturned_separation(pool, d1, b1, t);
  REQUIRE(returned.has_value());
  CHECK(*returned == std::nullopt);
  const auto resolved = co_await events::unresolved_scare(pool, d1, b1, t);
  REQUIRE(resolved.has_value());
  CHECK(*resolved == std::nullopt);
  // Before her line, the separation is still unreturned, and a user row ghosted inside it flags.
  co_await run_script(pool, message_sql("00000000-0000-0000-0000-0000000000f3", "user",
                                        "2026-12-10T06:30:00Z", "hello?", true));
  const auto earlier =
      co_await events::unreturned_separation(pool, d1, b1, at("2026-12-10T09:00:00Z"));
  REQUIRE(earlier.has_value());
  REQUIRE(earlier->has_value());
  CHECK(must(*earlier).second);
}

constexpr std::string_view KINDS_AND_ENDS =
    "SELECT string_agg(kind || ' ' || to_char(ends_at AT TIME ZONE 'UTC', 'HH24:MI'), ',' "
    "ORDER BY started_at, id) FROM engine.persona_events WHERE instance_id = "
    "'00000000-0000-0000-0000-0000000000b1'";

events::NewEvent new_event(std::string key, EventKind kind, std::string_view started,
                           std::string_view ends) {
  return events::NewEvent{
      .instance_id = id("00000000-0000-0000-0000-0000000000b1"),
      .session_id = id("00000000-0000-0000-0000-0000000000d1"),
      .event_key = std::move(key),
      .kind = kind,
      .started_at = at(started),
      .ends_at = at(ends),
  };
}

asio::awaitable<void> preempts(std::string url) {
  // Under way at 12:00: a foreground, a background and a scare. A foreground starting at 12:00
  // itself, one over at 12:00, one still to come, and a foreground of `...b2`.
  const std::string seed =
      event_sql("00000000-0000-0000-0000-0000000000e1", EventKind::PoliceEncounter,
                "2026-12-10T10:00:00Z", "2026-12-10T14:00:00Z") +
      event_sql("00000000-0000-0000-0000-0000000000e2", EventKind::TravelingTogether,
                "2026-12-10T08:00:00Z", "2026-12-10T20:00:00Z") +
      event_sql("00000000-0000-0000-0000-0000000000e3", EventKind::PeriodScare,
                "2026-12-10T09:00:00Z", "2026-12-10T21:00:00Z") +
      event_sql("00000000-0000-0000-0000-0000000000e4", EventKind::PoliceEncounter,
                "2026-12-10T12:00:00Z", "2026-12-10T15:00:00Z") +
      event_sql("00000000-0000-0000-0000-0000000000e5", EventKind::PoliceEncounter,
                "2026-12-10T07:00:00Z", "2026-12-10T12:00:00Z") +
      event_sql("00000000-0000-0000-0000-0000000000e6", EventKind::PoliceEncounter,
                "2026-12-10T16:00:00Z", "2026-12-10T17:00:00Z") +
      "INSERT INTO engine.persona_events (instance_id, event_key, kind, started_at, ends_at) "
      "VALUES ('00000000-0000-0000-0000-0000000000b2', 'k', 'police_encounter', "
      "'2026-12-10T10:00:00Z', '2026-12-10T14:00:00Z');";
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), seed);
  const auto placed = co_await events::insert_preempting(
      pool,
      new_event("k1", EventKind::BathingTogether, "2026-12-10T12:00:00Z", "2026-12-10T13:00:00Z"));
  REQUIRE(placed.has_value());
  CHECK(placed->kind == EventKind::BathingTogether);
  CHECK(placed->message_id == std::nullopt);
  const auto ends = co_await scalar<std::string>(
      pool, "SELECT string_agg(to_char(ends_at AT TIME ZONE 'UTC', 'HH24:MI'), ',' ORDER BY id) "
            "FROM engine.persona_events WHERE event_key LIKE '%-%'");
  CHECK(ends == "12:00,20:00,21:00,15:00,12:00,17:00");
  const auto other = co_await scalar<std::string>(
      pool, "SELECT to_char(ends_at AT TIME ZONE 'UTC', 'HH24:MI') FROM engine.persona_events "
            "WHERE instance_id = '00000000-0000-0000-0000-0000000000b2'");
  CHECK(other == "14:00");
  const auto read = co_await events::by_key(pool, id("00000000-0000-0000-0000-0000000000d1"), "k1");
  REQUIRE(read.has_value());
  CHECK(*read == std::optional(*placed));

  // A repeated key is an error, and what it had ended runs on.
  const auto repeat = co_await events::insert_preempting(
      pool,
      new_event("k1", EventKind::BathingTogether, "2026-12-10T12:30:00Z", "2026-12-10T13:30:00Z"));
  CHECK_FALSE(repeat.has_value());
  const auto running = co_await scalar<std::string>(
      pool, "SELECT to_char(ends_at AT TIME ZONE 'UTC', 'HH24:MI') FROM engine.persona_events "
            "WHERE event_key = 'k1'");
  CHECK(running == "13:00");

  // The caller's transaction: rolled back, nothing stays.
  auto connection = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*connection);
  REQUIRE(begun.has_value());
  const auto locked =
      co_await events::lock_instance(*connection, id("00000000-0000-0000-0000-0000000000b1"));
  REQUIRE(locked.has_value());
  const auto ended = co_await events::end_foreground_in_tx(
      *connection, id("00000000-0000-0000-0000-0000000000b1"), at("2026-12-10T12:30:00Z"));
  REQUIRE(ended.has_value());
  const auto in_tx = co_await events::insert_preempting_in_tx(
      *connection, new_event("k2", EventKind::HavingSexTogether, "2026-12-10T12:30:00Z",
                             "2026-12-10T13:30:00Z"));
  REQUIRE(in_tx.has_value());
  const auto rolled_back = co_await eros::store::execute_script(*connection, "ROLLBACK");
  REQUIRE(rolled_back.has_value());
  const auto after = co_await scalar<std::string>(
      pool, "SELECT string_agg(to_char(ends_at AT TIME ZONE 'UTC', 'HH24:MI'), ',') FROM "
            "engine.persona_events WHERE event_key IN ('k1', 'k2')");
  CHECK(after == "13:00");
}

// `place_together_in_tx` in a transaction of its own.
asio::awaitable<void> place(Pool pool, events::NewEvent e, Uuid message) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*connection);
  REQUIRE(begun.has_value());
  const auto placed = co_await events::place_together_in_tx(*connection, std::move(e), message);
  REQUIRE(placed.has_value());
  const auto committed = co_await eros::store::commit(*connection);
  REQUIRE(committed.has_value());
}

asio::awaitable<void> places_together(std::string url) {
  const std::string seed =
      message_sql("00000000-0000-0000-0000-0000000000f1", "user", "2026-12-10T11:00:00Z", "x",
                  false,
                  R"('{"action": {"type": "dance_together", "style": "tango", "fkk": true, )"
                  R"("response": "accept"}}')") +
      message_sql("00000000-0000-0000-0000-0000000000f2", "user", "2026-12-10T11:30:00Z", "x",
                  false,
                  R"('{"action": {"type": "walk_together", "fkk": true, "response": "accept"}}')") +
      message_sql("00000000-0000-0000-0000-0000000000f3", "user", "2026-12-10T11:40:00Z");
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), seed);
  const Uuid d1 = id("00000000-0000-0000-0000-0000000000d1");
  const Uuid tango = id("00000000-0000-0000-0000-0000000000f1");
  CHECK(events::points_at_the_user(EventKind::DancingTogether));
  CHECK_FALSE(events::points_at_the_user(EventKind::PoliceEncounter));

  co_await place(
      pool,
      new_event("t1", EventKind::DancingTogether, "2026-12-10T11:00:00Z", "2026-12-10T12:00:00Z"),
      tango);
  const auto danced = co_await events::by_key(pool, d1, "t1");
  REQUIRE(danced.has_value());
  REQUIRE(danced->has_value());
  CHECK(must(*danced).message_id == std::optional(tango));
  CHECK(must(*danced).fkk);
  CHECK(must(*danced).text == std::optional<std::string>("探戈"));
  const auto absent = co_await events::by_key(pool, d1, "t9");
  REQUIRE(absent.has_value());
  CHECK(*absent == std::nullopt);

  // The key is written: nothing changes. A new key ends the dance.
  co_await place(
      pool,
      new_event("t1", EventKind::JoggingTogether, "2026-12-10T11:20:00Z", "2026-12-10T12:20:00Z"),
      tango);
  const auto still = co_await scalar<std::string>(pool, std::string(KINDS_AND_ENDS));
  CHECK(still == "dancing_together 12:00");
  // The message's action places another kind: neither its words nor its flag are this event's.
  co_await place(
      pool,
      new_event("t2", EventKind::JoggingTogether, "2026-12-10T11:30:00Z", "2026-12-10T12:30:00Z"),
      id("00000000-0000-0000-0000-0000000000f2"));
  const auto moved = co_await scalar<std::string>(pool, std::string(KINDS_AND_ENDS));
  CHECK(moved == "dancing_together 11:30,jogging_together 12:30");
  const auto jog = co_await events::by_key(pool, d1, "t2");
  REQUIRE(jog.has_value());
  CHECK_FALSE(must(*jog).fkk);
  CHECK(must(*jog).text == std::nullopt);

  // While a date has not ended at the start, nothing is placed.
  co_await run_script(pool, event_sql("00000000-0000-0000-0000-0000000000e9", EventKind::OnADate,
                                      "2026-12-10T13:00:00Z", "2026-12-10T14:00:00Z"));
  co_await place(
      pool,
      new_event("t3", EventKind::JoggingTogether, "2026-12-10T12:00:00Z", "2026-12-10T13:00:00Z"),
      tango);
  const auto on_a_date = co_await events::by_key(pool, d1, "t3");
  REQUIRE(on_a_date.has_value());
  CHECK(*on_a_date == std::nullopt);
  co_await place(
      pool,
      new_event("t4", EventKind::JoggingTogether, "2026-12-10T14:00:00Z", "2026-12-10T15:00:00Z"),
      id("00000000-0000-0000-0000-0000000000f3"));
  const auto after_date = co_await events::by_key(pool, d1, "t4");
  REQUIRE(after_date.has_value());
  CHECK(after_date->has_value());

  const auto action = co_await events::action_of(pool, tango);
  REQUIRE(action.has_value());
  CHECK(must(*action)["style"] == "tango");
  const auto no_action =
      co_await events::action_of(pool, id("00000000-0000-0000-0000-0000000000f3"));
  REQUIRE(no_action.has_value());
  CHECK(*no_action == std::nullopt);
  const auto no_message =
      co_await events::action_of(pool, id("00000000-0000-0000-0000-0000000000f9"));
  REQUIRE(no_message.has_value());
  CHECK(*no_message == std::nullopt);
}

asio::awaitable<void> ends_after_and_ever(std::string url) {
  const std::string seed =
      event_sql("00000000-0000-0000-0000-0000000000e1", EventKind::BathingTogether,
                "2026-12-10T10:00:00Z", "2026-12-10T13:00:00Z") +
      event_sql("00000000-0000-0000-0000-0000000000e2", EventKind::HavingSexTogether,
                "2026-12-10T11:00:00Z", "2026-12-10T13:00:00Z") +
      event_sql("00000000-0000-0000-0000-0000000000e3", EventKind::TravelingTogether,
                "2026-01-01T09:00:00Z", "2026-01-01T20:00:00Z") +
      event_sql("00000000-0000-0000-0000-0000000000e4", EventKind::TravelingTogether,
                "2026-12-10T09:00:00Z", "2026-12-10T20:00:00Z") +
      event_sql("00000000-0000-0000-0000-0000000000e5", EventKind::Period, "2026-12-09T12:00:00Z",
                "2026-12-14T12:00:00Z") +
      "INSERT INTO engine.persona_events (instance_id, event_key, kind, started_at, ends_at) "
      "VALUES ('00000000-0000-0000-0000-0000000000b2', 'k', 'period', '2026-12-09T12:00:00Z', "
      "'2026-12-14T12:00:00Z');";
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), seed);
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  const Uuid b2 = id("00000000-0000-0000-0000-0000000000b2");
  // Started before the cause, not at it.
  const auto ended = co_await events::end_intimate_after(pool, b1, at("2026-12-10T11:00:00Z"),
                                                         at("2026-12-10T12:00:00Z"));
  REQUIRE(ended.has_value());
  CHECK(*ended == 1);
  const auto ends = co_await scalar<std::string>(
      pool, "SELECT string_agg(to_char(ends_at AT TIME ZONE 'UTC', 'HH24:MI'), ',' ORDER BY id) "
            "FROM engine.persona_events WHERE kind IN ('bathing_together', 'having_sex_together')");
  CHECK(ends == "12:00,13:00");

  const std::vector<EventKind> trip_or_police{
      EventKind::PoliceEncounter,
      EventKind::TravelingTogether,
  };
  const std::vector<EventKind> police{EventKind::PoliceEncounter};
  const auto traveled = co_await events::ever(pool, b1, trip_or_police);
  REQUIRE(traveled.has_value());
  CHECK(*traveled);
  const auto arrested = co_await events::ever(pool, b1, police);
  REQUIRE(arrested.has_value());
  CHECK_FALSE(*arrested);
  const auto by_start =
      co_await events::ever_by(pool, b1, trip_or_police, at("2026-01-01T09:00:00Z"));
  REQUIRE(by_start.has_value());
  CHECK(*by_start);
  const auto before_start =
      co_await events::ever_by(pool, b1, trip_or_police, at("2026-01-01T08:59:59Z"));
  REQUIRE(before_start.has_value());
  CHECK_FALSE(*before_start);

  // The trip; a period is no background.
  const std::vector<Uuid> both{b1, b2};
  const auto backgrounds = co_await events::backgrounds_at(pool, both, at("2026-12-10T12:00:00Z"));
  REQUIRE(backgrounds.has_value());
  REQUIRE(backgrounds->size() == 1);
  CHECK(backgrounds->at(b1).id == id("00000000-0000-0000-0000-0000000000e4"));
  const auto over = co_await events::backgrounds_at(pool, both, at("2026-12-10T20:00:00Z"));
  REQUIRE(over.has_value());
  CHECK(over->empty());
}

asio::awaitable<bool> woke(Pool pool, Timestamp moment) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto just = co_await events::just_woke(pool, id("00000000-0000-0000-0000-0000000000d1"),
                                               id("00000000-0000-0000-0000-0000000000b1"), moment);
  REQUIRE(just.has_value());
  co_return *just;
}

asio::awaitable<void> wakes(std::string url) {
  const std::string seed =
      event_sql("00000000-0000-0000-0000-0000000000e1", EventKind::AsleepTogether,
                "2026-12-10T08:00:00Z", "2026-12-10T11:00:00Z") +
      message_sql("00000000-0000-0000-0000-0000000000f1", "assistant", "2026-12-10T11:00:00Z") +
      message_sql("00000000-0000-0000-0000-0000000000f2", "assistant", "2026-12-10T11:10:00Z",
                  "  ") +
      message_sql("00000000-0000-0000-0000-0000000000f3", "user", "2026-12-10T11:20:00Z") +
      message_sql("00000000-0000-0000-0000-0000000000f4", "assistant", "2026-12-10T11:30:00Z");
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), seed);
  const bool asleep = co_await woke(pool, at("2026-12-10T10:59:59Z"));
  CHECK_FALSE(asleep);
  // Her blank row, the user's and one at the end itself use nothing up; her line does.
  const bool awake = co_await woke(pool, at("2026-12-10T11:29:59Z"));
  CHECK(awake);
  const bool said = co_await woke(pool, at("2026-12-10T11:30:00Z"));
  CHECK_FALSE(said);
}

chat::ProactiveInsert telling(std::string_view message) {
  return chat::ProactiveInsert{
      .id = id(message),
      .content = "guess where I am",
      .generation_id = "g1",
      .metadata = eros::core::Value{{"proactive", "life_event"}},
      .llm_attempts = std::nullopt,
      .gateway_errors = std::nullopt,
  };
}

asio::awaitable<bool> inserts(Pool pool, events::NewEvent e,
                              std::optional<chat::ProactiveInsert> message) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto written = co_await events::insert(pool, std::move(e), std::move(message));
  INFO((written ? std::string() : to_string(written.error())));
  REQUIRE(written.has_value());
  co_return written->has_value();
}

asio::awaitable<void> draws(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(
      std::move(url), "INSERT INTO engine.llm_generations (generation_id, task) VALUES ('g1', 'x');"
                      "UPDATE engine.chat_sessions SET last_active_at = '2026-01-01T00:00:00Z';");
  const auto told = co_await events::insert(
      pool,
      new_event("k1", EventKind::PoliceEncounter, "2026-12-10T10:00:00Z", "2026-12-10T12:00:00Z"),
      telling("00000000-0000-0000-0000-0000000000f1"));
  INFO((told ? std::string() : to_string(told.error())));
  REQUIRE(told.has_value());
  REQUIRE(told->has_value());
  const events::Inserted& first = must(*told);
  CHECK(first.event.message_id == std::optional(id("00000000-0000-0000-0000-0000000000f1")));
  CHECK(must(first.message).sent_at == at("2026-12-10T10:00:00Z"));
  CHECK(must(first.message).content == "guess where I am");
  const auto touched = co_await scalar<bool>(
      pool, "SELECT last_active_at > '2026-06-01' FROM engine.chat_sessions WHERE id = "
            "'00000000-0000-0000-0000-0000000000d1'");
  CHECK(touched);

  // A foreground waits for the foreground, a background for either; the message goes with it.
  const bool foreground = co_await inserts(
      pool,
      new_event("k2", EventKind::PoliceEncounter, "2026-12-10T11:00:00Z", "2026-12-10T13:00:00Z"),
      telling("00000000-0000-0000-0000-0000000000f2"));
  CHECK_FALSE(foreground);
  const bool background = co_await inserts(
      pool, new_event("k3", EventKind::LongTrip, "2026-12-10T11:00:00Z", "2026-12-11T11:00:00Z"),
      std::nullopt);
  CHECK_FALSE(background);
  // Over at 12:00. A repeated key writes nothing.
  const bool repeated = co_await inserts(
      pool,
      new_event("k1", EventKind::PoliceEncounter, "2026-12-10T12:00:00Z", "2026-12-10T13:00:00Z"),
      std::nullopt);
  CHECK_FALSE(repeated);
  const bool trip = co_await inserts(
      pool, new_event("k3", EventKind::LongTrip, "2026-12-10T12:00:00Z", "2026-12-11T11:00:00Z"),
      std::nullopt);
  CHECK(trip);
  // On the trip a foreground lands and another background does not.
  const bool on_trip = co_await inserts(
      pool,
      new_event("k4", EventKind::PoliceEncounter, "2026-12-10T13:00:00Z", "2026-12-10T14:00:00Z"),
      std::nullopt);
  CHECK(on_trip);
  const bool sick = co_await inserts(
      pool, new_event("k5", EventKind::Sick, "2026-12-10T15:00:00Z", "2026-12-11T15:00:00Z"),
      std::nullopt);
  CHECK_FALSE(sick);

  // An ask waiting in a sibling session holds everything.
  co_await run_script(pool, "INSERT INTO engine.life_choices (session_id, kind, asked_at) VALUES "
                            "('00000000-0000-0000-0000-0000000000d2', 'confess', now());");
  const bool while_asked = co_await inserts(
      pool,
      new_event("k6", EventKind::PoliceEncounter, "2026-12-12T13:00:00Z", "2026-12-12T14:00:00Z"),
      std::nullopt);
  CHECK_FALSE(while_asked);
  const auto messages =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.chat_messages");
  CHECK(messages == 1);
}

asio::awaitable<void> scare_blocks_nothing(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(
      std::move(url), event_sql("00000000-0000-0000-0000-0000000000e1", EventKind::PeriodScare,
                                "2026-12-09T12:00:00Z", "2026-12-13T12:00:00Z"));
  const bool background = co_await inserts(
      pool, new_event("sick", EventKind::Sick, "2026-12-10T12:00:00Z", "2026-12-12T12:00:00Z"),
      std::nullopt);
  CHECK(background);
  const bool foreground = co_await inserts(
      pool,
      new_event("reading", EventKind::Reading, "2026-12-10T13:00:00Z", "2026-12-10T14:00:00Z"),
      std::nullopt);
  CHECK(foreground);
}

// The draw waits for the transaction that holds the instance's lock, and then sees the separation
// that transaction wrote; its message goes with it.
asio::awaitable<void> draw_waits(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const Pool pool = co_await seeded_pool(
      std::move(url),
      "INSERT INTO engine.llm_generations (generation_id, task) VALUES ('g1', 'x');");
  auto accepting = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*accepting);
  REQUIRE(begun.has_value());
  const auto space = co_await events::insert_preempting_in_tx(
      *accepting,
      new_event("space", EventKind::TakingSpace, "2026-12-10T10:00:00Z", "2026-12-10T22:00:00Z"));
  REQUIRE(space.has_value());

  const auto drawing =
      start(executor, inserts(pool,
                              new_event("work", EventKind::TempWork, "2026-12-10T11:00:00Z",
                                        "2026-12-10T15:00:00Z"),
                              telling("00000000-0000-0000-0000-0000000000f1")));
  co_await wait_for_lock_wait(pool);
  CHECK_FALSE(drawing->has_value());
  const auto committed = co_await eros::store::commit(*accepting);
  REQUIRE(committed.has_value());
  const bool drawn = co_await finish(drawing);
  CHECK_FALSE(drawn);

  const auto rows =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.persona_events");
  CHECK(rows == 1);
  const auto messages =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.chat_messages");
  CHECK(messages == 0);
  const auto now = co_await events::current(pool, id("00000000-0000-0000-0000-0000000000b1"),
                                            std::nullopt, at("2026-12-10T11:00:00Z"), std::nullopt);
  REQUIRE(now.has_value());
  CHECK(must(now->foreground).id == space->id);
}

} // namespace

TEST_CASE("repo_events::current_and_recent", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, current_and_recent(database.url()));
}

TEST_CASE("repo_events::end_intimate_after_message", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, ends_intimate(database.url()));
}

TEST_CASE("repo_events::unexplained_offline_separation_and_scare", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, afters(database.url()));
}

TEST_CASE("repo_events::insert_preempting_ends_the_foreground_alone", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, preempts(database.url()));
}

TEST_CASE("repo_events::place_together_in_tx_and_by_key", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, places_together(database.url()));
}

TEST_CASE("repo_events::end_intimate_after_ever_and_backgrounds_at", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, ends_after_and_ever(database.url()));
}

TEST_CASE("repo_events::just_woke", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, wakes(database.url()));
}

TEST_CASE("repo_events::insert_waits_for_what_is_under_way", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, draws(database.url()));
}

TEST_CASE("repo_events::a_scare_under_way_blocks_no_write", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, scare_blocks_nothing(database.url()));
}

TEST_CASE("repo_events::a_draw_waits_for_an_accept_in_flight_and_then_yields_to_it", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, draw_waits(database.url()));
}
