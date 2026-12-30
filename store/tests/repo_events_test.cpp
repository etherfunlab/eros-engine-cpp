// SPDX-License-Identifier: MIT
#include "eros/store/repo/events.hpp"

#include "eros/core/cycle.hpp"
#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace events = eros::store::repo::events;
using eros::core::EventKind;
using eros::core::Timestamp;
using eros::core::Uuid;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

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
