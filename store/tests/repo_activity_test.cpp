// SPDX-License-Identifier: MIT
#include "eros/store/repo/activity.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace activity = eros::store::repo::activity;
using eros::core::Timestamp;
using eros::core::Uuid;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

// Two dates of `...d1`: `...a1` 10:00–12:00, played in `...d5`, invited by `...f1`; `...a2`
// 13:00–14:00, played in `...d6`, its event row missing. Her line `...f2` at 12:30.
constexpr std::string_view DATES = R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('00000000-0000-0000-0000-0000000000d5', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'activity'),
  ('00000000-0000-0000-0000-0000000000d6', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'activity');
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000d1', 'user',
   'date?', '2026-12-01T09:59:00Z');
INSERT INTO engine.persona_events
  (id, instance_id, session_id, event_key, kind, started_at, ends_at) VALUES
  ('00000000-0000-0000-0000-0000000000e1', '00000000-0000-0000-0000-0000000000b1',
   '00000000-0000-0000-0000-0000000000d1', 'activity:1', 'on_a_date', '2026-12-01T10:00:00Z',
   '2026-12-01T12:00:00Z');
INSERT INTO engine.activities
  (id, session_id, sub_session_id, message_id, event_id, duration, place, content, created_at)
VALUES
  ('00000000-0000-0000-0000-0000000000a1', '00000000-0000-0000-0000-0000000000d1',
   '00000000-0000-0000-0000-0000000000d5', '00000000-0000-0000-0000-0000000000f1',
   '00000000-0000-0000-0000-0000000000e1', 'mid', 'park', 'walk', '2026-12-01T09:59:30Z'),
  ('00000000-0000-0000-0000-0000000000a2', '00000000-0000-0000-0000-0000000000d1',
   '00000000-0000-0000-0000-0000000000d6', NULL, NULL, 'short', 'cafe', 'coffee',
   '2026-12-01T12:59:00Z');
)";

asio::awaitable<bool> date_on(Pool pool, std::optional<Uuid> invitation, Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto on =
      co_await activity::date_on(pool, id("00000000-0000-0000-0000-0000000000b1"), invitation, now);
  REQUIRE(on.has_value());
  co_return *on;
}

asio::awaitable<void> reads(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(DATES));
  const Uuid d1 = id("00000000-0000-0000-0000-0000000000d1");
  const Uuid invitation = id("00000000-0000-0000-0000-0000000000f1");

  // One that has not started yet counts; the invitation's own date does not.
  const bool before_start = co_await date_on(pool, std::nullopt, at("2026-12-01T09:00:00Z"));
  CHECK(before_start);
  const bool during = co_await date_on(pool, std::nullopt, at("2026-12-01T11:59:59Z"));
  CHECK(during);
  const bool own = co_await date_on(pool, invitation, at("2026-12-01T11:00:00Z"));
  CHECK_FALSE(own);
  const bool after = co_await date_on(pool, std::nullopt, at("2026-12-01T12:00:00Z"));
  CHECK_FALSE(after);

  const activity::ActivityRecord first{
      .id = id("00000000-0000-0000-0000-0000000000a1"),
      .session_id = d1,
      .sub_session_id = id("00000000-0000-0000-0000-0000000000d5"),
      .message_id = invitation,
      .event_id = id("00000000-0000-0000-0000-0000000000e1"),
      .duration = "mid",
      .place = "park",
      .content = "walk",
      .started_at = at("2026-12-01T10:00:00Z"),
      .ends_at = at("2026-12-01T12:00:00Z"),
      .settle_claimed_at = std::nullopt,
      .settled_at = std::nullopt,
      .created_at = at("2026-12-01T09:59:30Z"),
  };
  const auto by_sub =
      co_await activity::by_sub_session(pool, id("00000000-0000-0000-0000-0000000000d5"));
  REQUIRE(by_sub.has_value());
  CHECK(*by_sub == std::optional(first));
  const auto missing_event =
      co_await activity::by_sub_session(pool, id("00000000-0000-0000-0000-0000000000d6"));
  REQUIRE(missing_event.has_value());
  REQUIRE(missing_event->has_value());
  CHECK(must(*missing_event).started_at == std::nullopt);
  CHECK(must(*missing_event).ends_at == std::nullopt);
  const auto none = co_await activity::by_sub_session(pool, d1);
  REQUIRE(none.has_value());
  CHECK(*none == std::nullopt);

  CHECK(first.status_at(at("2026-12-01T11:00:00Z")) == activity::ActivityStatus::Ongoing);
  CHECK(first.status_at(at("2026-12-01T12:00:00Z")) == activity::ActivityStatus::Ended);
  CHECK(must(*missing_event).status_at(at("2026-12-01T11:00:00Z")) ==
        activity::ActivityStatus::Ended);
  activity::ActivityRecord settled = first;
  settled.settled_at = at("2026-12-01T12:10:00Z");
  CHECK(settled.status_at(at("2026-12-01T11:00:00Z")) == activity::ActivityStatus::Settled);
  CHECK(activity::as_str(activity::ActivityStatus::Ongoing) == "ongoing");
  CHECK(activity::as_str(activity::ActivityStatus::Ended) == "ended");
  CHECK(activity::as_str(activity::ActivityStatus::Settled) == "settled");

  // The newest unsettled date of the instance; settled and archived parents hold none.
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  const auto unsettled = co_await activity::unsettled_for_instance(pool, b1);
  REQUIRE(unsettled.has_value());
  REQUIRE(unsettled->has_value());
  CHECK(must(*unsettled).id == id("00000000-0000-0000-0000-0000000000a2"));
  co_await run_script(pool, "UPDATE engine.activities SET settled_at = now() WHERE id = "
                            "'00000000-0000-0000-0000-0000000000a2'");
  const auto older = co_await activity::unsettled_for_instance(pool, b1);
  REQUIRE(older.has_value());
  CHECK(*older == std::optional(first));

  // Back from the date until her first line with text after it.
  const auto back = co_await activity::returned_from(pool, d1, at("2026-12-01T12:20:00Z"));
  REQUIRE(back.has_value());
  CHECK(*back == std::optional(first));
  const auto too_soon = co_await activity::returned_from(pool, d1, at("2026-12-01T11:00:00Z"));
  REQUIRE(too_soon.has_value());
  CHECK(*too_soon == std::nullopt);
  co_await run_script(pool, "INSERT INTO engine.chat_messages (session_id, role, content, sent_at) "
                            "VALUES ('00000000-0000-0000-0000-0000000000d1', 'assistant', ' ', "
                            "'2026-12-01T12:10:00Z'), ('00000000-0000-0000-0000-0000000000d1', "
                            "'assistant', 'back!', '2026-12-01T12:30:00Z')");
  const auto blank_only = co_await activity::returned_from(pool, d1, at("2026-12-01T12:20:00Z"));
  REQUIRE(blank_only.has_value());
  CHECK(*blank_only == std::optional(first));
  const auto said = co_await activity::returned_from(pool, d1, at("2026-12-01T12:30:00Z"));
  REQUIRE(said.has_value());
  CHECK(*said == std::nullopt);

  co_await run_script(pool, "UPDATE engine.chat_sessions SET archived = true WHERE id = "
                            "'00000000-0000-0000-0000-0000000000d1'");
  const auto archived = co_await activity::unsettled_for_instance(pool, b1);
  REQUIRE(archived.has_value());
  CHECK(*archived == std::nullopt);
}

} // namespace

TEST_CASE("repo_activity::date_on_and_reads", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, reads(database.url()));
}
