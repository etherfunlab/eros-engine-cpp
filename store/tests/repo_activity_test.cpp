// SPDX-License-Identifier: MIT
#include "eros/store/repo/activity.hpp"

#include "eros/core/affinity_fwd.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/events.hpp"
#include "support/background.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace activity = eros::store::repo::activity;
namespace affinity = eros::store::repo::affinity;
namespace events = eros::store::repo::events;
using eros::core::DateDuration;
using eros::core::Duration;
using eros::core::Timestamp;
using eros::core::Uuid;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::finish;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::start;
using eros::store::testing::TestDatabase;
using eros::store::testing::wait_for_lock_wait;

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

// The invitation `...f1` of `...d1` at 10:00, her reply at 10:00:05, and a second invitation
// `...f3` with no reply. A trip runs all day and an incident from 09:00 to 13:00.
constexpr std::string_view INVITED = R"(
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, metadata) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000d1', 'user',
   'date?', '2026-12-01T10:00:00Z', '{"action": {"type": "ask_date"}}'),
  ('00000000-0000-0000-0000-0000000000f3', '00000000-0000-0000-0000-0000000000d1', 'user',
   'again?', '2026-12-01T10:30:00Z', '{"action": {"type": "ask_date"}}');
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, user_message_id) VALUES
  ('00000000-0000-0000-0000-0000000000f2', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   'yes', '2026-12-01T10:00:05Z', '00000000-0000-0000-0000-0000000000f1');
INSERT INTO engine.persona_events
  (id, instance_id, session_id, event_key, kind, started_at, ends_at) VALUES
  ('00000000-0000-0000-0000-0000000000e1', '00000000-0000-0000-0000-0000000000b1',
   '00000000-0000-0000-0000-0000000000d1', 'trip', 'traveling_together', '2026-12-01T00:00:00Z',
   '2026-12-02T00:00:00Z'),
  ('00000000-0000-0000-0000-0000000000e2', '00000000-0000-0000-0000-0000000000b1',
   '00000000-0000-0000-0000-0000000000d1', 'police', 'police_encounter', '2026-12-01T09:00:00Z',
   '2026-12-01T13:00:00Z');
)";

activity::NewActivity new_date(std::string_view message, DateDuration duration) {
  return activity::NewActivity{
      .session_id = id("00000000-0000-0000-0000-0000000000d1"),
      .user_id = id("00000000-0000-0000-0000-0000000000c1"),
      .instance_id = id("00000000-0000-0000-0000-0000000000b1"),
      .message_id = id(message),
      .duration = duration,
      .place = "park",
      .content = "walk",
  };
}

asio::awaitable<std::optional<activity::ActivityRecord>>
open_date(Pool pool, activity::NewActivity a, Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto opened = co_await activity::accept(pool, std::move(a), now);
  INFO((opened ? std::string() : to_string(opened.error())));
  REQUIRE(opened.has_value());
  co_return std::move(*opened);
}

asio::awaitable<void> accepts(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(INVITED));
  const Timestamp now = at("2026-12-01T10:00:09Z");
  const auto opened = co_await open_date(
      pool, new_date("00000000-0000-0000-0000-0000000000f1", DateDuration::Mid), now);
  REQUIRE(opened.has_value());
  const activity::ActivityRecord& date = must(opened);
  CHECK(date.session_id == id("00000000-0000-0000-0000-0000000000d1"));
  CHECK(date.message_id == std::optional(id("00000000-0000-0000-0000-0000000000f1")));
  CHECK(date.duration == "mid");
  CHECK(activity::duration_of(date) == DateDuration::Mid);
  CHECK(date.place == "park");
  CHECK(date.content == "walk");
  // It starts at her reply, not at the clock.
  CHECK(date.started_at == std::optional(at("2026-12-01T10:00:05Z")));
  CHECK(date.ends_at == std::optional(at("2026-12-01T10:00:05Z") +
                                      Duration::hours(eros::core::hours(DateDuration::Mid))));
  const auto sub = co_await row<std::tuple<std::string, Uuid, Uuid, bool>>(
      pool,
      "SELECT channel, user_id, instance_id, archived FROM engine.chat_sessions WHERE id = '" +
          date.sub_session_id.to_string() + "'");
  CHECK(sub == std::tuple<std::string, Uuid, Uuid, bool>{
                   "activity", id("00000000-0000-0000-0000-0000000000c1"),
                   id("00000000-0000-0000-0000-0000000000b1"), false});
  const auto event = co_await row<std::tuple<std::string, std::string, Uuid>>(
      pool, "SELECT kind, event_key, session_id FROM engine.persona_events WHERE id = '" +
                must(date.event_id).to_string() + "'");
  CHECK(event == std::tuple<std::string, std::string, Uuid>{
                     "on_a_date", "activity:00000000-0000-0000-0000-0000000000f1",
                     id("00000000-0000-0000-0000-0000000000d1")});
  const auto answered = co_await scalar<std::string>(
      pool, "SELECT metadata->'action'->>'response' FROM engine.chat_messages WHERE id = "
            "'00000000-0000-0000-0000-0000000000f1'");
  CHECK(answered == "accept");
  // The incident ends at the date's start; the trip runs on.
  const auto ends = co_await scalar<std::string>(
      pool, "SELECT string_agg(to_char(ends_at AT TIME ZONE 'UTC', 'HH24:MI:SS'), ',' ORDER BY id) "
            "FROM engine.persona_events WHERE kind <> 'on_a_date'");
  CHECK(ends == "00:00:00,10:00:05");

  // The same invitation gets its date back, with nothing opened a second time.
  const auto again =
      co_await open_date(pool, new_date("00000000-0000-0000-0000-0000000000f1", DateDuration::Mid),
                         at("2026-12-01T10:01:00Z"));
  CHECK(again == opened);
  // Another one while a date runs: her answer is recorded, and nothing opens.
  const auto second = new_date("00000000-0000-0000-0000-0000000000f3", DateDuration::Short);
  const auto refused = co_await open_date(pool, second, at("2026-12-01T10:30:00Z"));
  CHECK(refused == std::nullopt);
  const auto counts = co_await row<std::tuple<std::int64_t, std::int64_t, std::int64_t>>(
      pool, "SELECT (SELECT count(*) FROM engine.activities), (SELECT count(*) FROM "
            "engine.chat_sessions WHERE channel = 'activity'), (SELECT count(*) FROM "
            "engine.chat_messages WHERE metadata->'action'->>'response' = 'accept')");
  CHECK(counts == std::tuple<std::int64_t, std::int64_t, std::int64_t>{1, 1, 2});

  const auto got = co_await activity::get(pool, date.id);
  REQUIRE(got.has_value());
  CHECK(*got == opened);
  const auto unknown = co_await activity::get(pool, id("00000000-0000-0000-0000-0000000000ff"));
  REQUIRE(unknown.has_value());
  CHECK(*unknown == std::nullopt);

  // Before its start, at its end, and in between.
  const Timestamp start = must(date.started_at);
  const auto too_soon = co_await activity::end_early(pool, date.id, start);
  REQUIRE(too_soon.has_value());
  CHECK_FALSE(*too_soon);
  const auto ended = co_await activity::end_early(pool, date.id, at("2026-12-01T10:40:00Z"));
  REQUIRE(ended.has_value());
  CHECK(*ended);
  const auto over = co_await activity::end_early(pool, date.id, at("2026-12-01T10:40:00Z"));
  REQUIRE(over.has_value());
  CHECK_FALSE(*over);

  // With the first over, the next opens; without her reply it starts at the clock.
  const auto next = co_await open_date(pool, second, at("2026-12-01T10:40:00Z"));
  REQUIRE(next.has_value());
  CHECK(must(next).started_at == std::optional(at("2026-12-01T10:40:00Z")));
  CHECK(must(next).ends_at ==
        std::optional(at("2026-12-01T10:40:00Z") +
                      Duration::hours(eros::core::hours(DateDuration::Short))));
  CHECK(activity::duration_of(must(next)) == DateDuration::Short);
}

asio::awaitable<void> accepts_on_an_archived_parent(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(
      std::move(url), std::string(INVITED) + "UPDATE engine.chat_sessions SET archived = true;");
  const auto opened =
      co_await open_date(pool, new_date("00000000-0000-0000-0000-0000000000f1", DateDuration::Mid),
                         at("2026-12-01T10:00:09Z"));
  CHECK(opened == std::nullopt);
  const auto written = co_await row<std::tuple<std::int64_t, std::int64_t, std::string>>(
      pool, "SELECT (SELECT count(*) FROM engine.activities), (SELECT count(*) FROM "
            "engine.persona_events WHERE kind = 'on_a_date'), (SELECT "
            "metadata->'action'->>'response' FROM engine.chat_messages WHERE id = "
            "'00000000-0000-0000-0000-0000000000f1')");
  CHECK(written == std::tuple<std::int64_t, std::int64_t, std::string>{0, 0, "accept"});
}

asio::awaitable<activity::SettleClaim> claim(Pool pool, Uuid activity_id, Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto claimed = co_await activity::claim_settlement(pool, activity_id, now, Duration::minutes(10));
  REQUIRE(claimed.has_value());
  co_return std::move(*claimed);
}

asio::awaitable<void> settlement(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(DATES));
  const Uuid a1 = id("00000000-0000-0000-0000-0000000000a1");
  const Timestamp noon = at("2026-12-01T12:00:00Z");

  const auto first = co_await claim(pool, a1, noon);
  REQUIRE(std::holds_alternative<activity::SettleClaim::Claimed>(first.value));
  const auto& taken = std::get<activity::SettleClaim::Claimed>(first.value).activity;
  CHECK(taken.id == a1);
  CHECK(taken.settle_claimed_at == std::optional(noon));
  CHECK(taken.started_at == std::optional(at("2026-12-01T10:00:00Z")));

  // Live until it is older than ten minutes; then abandoned, and taken over.
  const auto held = co_await claim(pool, a1, noon + Duration::minutes(10));
  CHECK(std::holds_alternative<activity::SettleClaim::Held>(held.value));
  const Timestamp later = noon + Duration::minutes(10) + Duration::seconds(1);
  const auto stale = co_await claim(pool, a1, later);
  REQUIRE(std::holds_alternative<activity::SettleClaim::Claimed>(stale.value));
  CHECK(std::get<activity::SettleClaim::Claimed>(stale.value).activity.settle_claimed_at ==
        std::optional(later));

  // The first caller's release leaves the claim that took over; the holder's gives it back.
  const auto not_mine = co_await activity::release_claim(pool, a1, noon);
  REQUIRE(not_mine.has_value());
  const auto still_held = co_await claim(pool, a1, later);
  CHECK(std::holds_alternative<activity::SettleClaim::Held>(still_held.value));
  const auto released = co_await activity::release_claim(pool, a1, later);
  REQUIRE(released.has_value());
  const auto retaken = co_await claim(pool, a1, later);
  CHECK(std::holds_alternative<activity::SettleClaim::Claimed>(retaken.value));

  // Settled once; a repeat keeps the first stamp, and a release does not touch it.
  auto connection = (co_await pool.acquire()).value();
  const Timestamp settled_at = later + Duration::seconds(5);
  const auto marked = co_await activity::mark_settled_in_tx(*connection, a1, settled_at);
  REQUIRE(marked.has_value());
  const auto repeat =
      co_await activity::mark_settled_in_tx(*connection, a1, settled_at + Duration::hours(1));
  REQUIRE(repeat.has_value());
  const auto too_late = co_await activity::release_claim(pool, a1, later);
  REQUIRE(too_late.has_value());
  const auto settled = co_await claim(pool, a1, later + Duration::hours(2));
  REQUIRE(std::holds_alternative<activity::SettleClaim::Settled>(settled.value));
  const auto& row = std::get<activity::SettleClaim::Settled>(settled.value).activity;
  CHECK(row.settled_at == std::optional(settled_at));
  CHECK(row.settle_claimed_at == std::optional(later));

  const auto missing = co_await activity::claim_settlement(
      pool, id("00000000-0000-0000-0000-0000000000ff"), noon, Duration::minutes(10));
  REQUIRE_FALSE(missing.has_value());
  CHECK(missing.error().kind == eros::store::ErrorKind::RowNotFound);
}

// The settlement event of `...a1`, on the row of `...d1`, and one of another activity.
constexpr std::string_view SETTLEMENT = R"(
INSERT INTO engine.companion_affinity (id, session_id, user_id, instance_id) VALUES
  ('00000000-0000-0000-0000-0000000000aa', '00000000-0000-0000-0000-0000000000d1',
   '00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1');
INSERT INTO engine.companion_affinity_events
  (affinity_id, event_type, context, effective_deltas, effective_line_deltas, label_changes)
VALUES
  ('00000000-0000-0000-0000-0000000000aa', 'activity',
   '{"activity_id": "00000000-0000-0000-0000-0000000000a1"}',
   '{"warmth": 0, "trust": 0.25, "intrigue": 0, "intimacy": 0, "patience": 0, "tension": 0}',
   '{"bond": 0.125, "chemistry": 0}', NULL);
INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES
  ('00000000-0000-0000-0000-0000000000f3', '00000000-0000-0000-0000-0000000000d1', 'user', 'x');
UPDATE engine.activities SET message_id = '00000000-0000-0000-0000-0000000000f3'
  WHERE id = '00000000-0000-0000-0000-0000000000a2';
)";

asio::awaitable<void> receipts(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool =
      co_await seeded_pool(std::move(url), std::string(DATES) + std::string(SETTLEMENT));
  const std::vector<Uuid> invitations{
      id("00000000-0000-0000-0000-0000000000f3"),
      id("00000000-0000-0000-0000-0000000000f1"),
      id("00000000-0000-0000-0000-0000000000ff"),
  };
  // Oldest first; before the settlement is stamped, its event is not read.
  const auto before = co_await activity::by_message_ids(pool, invitations);
  REQUIRE(before.has_value());
  REQUIRE(before->size() == 2);
  CHECK(before->at(0).first.id == id("00000000-0000-0000-0000-0000000000a1"));
  CHECK(before->at(0).second == std::nullopt);
  CHECK(before->at(1).first.id == id("00000000-0000-0000-0000-0000000000a2"));

  co_await run_script(pool, "UPDATE engine.activities SET settled_at = now()");
  const auto after = co_await activity::by_message_ids(pool, invitations);
  REQUIRE(after.has_value());
  REQUIRE(after->size() == 2);
  CHECK(after->at(0).second == std::optional(affinity::EventDeltas{
                                   .effective = eros::core::AffinityDeltas{.trust = 0.25},
                                   .lines = affinity::LineDeltas{.bond = 0.125, .chemistry = 0.0},
                                   .label_changes = std::nullopt,
                               }));
  // Settled with no event to show.
  CHECK(after->at(1).second == std::nullopt);
  const auto none = co_await activity::by_message_ids(pool, {});
  REQUIRE(none.has_value());
  CHECK(none->empty());
}

asio::awaitable<void> transcripts(std::string url) {
  // In `...d5`: four user rows, one unanswered, one answered blankly, one blank itself.
  const std::string rows = R"(
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES
  ('00000000-0000-0000-0000-000000000101', '00000000-0000-0000-0000-0000000000d5', 'user', 'a',
   '2026-12-01T10:01:00Z'),
  ('00000000-0000-0000-0000-000000000103', '00000000-0000-0000-0000-0000000000d5', 'user', ' ',
   '2026-12-01T10:03:00Z'),
  ('00000000-0000-0000-0000-000000000105', '00000000-0000-0000-0000-0000000000d5', 'user', 'c',
   '2026-12-01T10:05:00Z'),
  ('00000000-0000-0000-0000-000000000107', '00000000-0000-0000-0000-0000000000d5', 'user', 'd',
   '2026-12-01T10:07:00Z');
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, user_message_id) VALUES
  ('00000000-0000-0000-0000-000000000102', '00000000-0000-0000-0000-0000000000d5', 'assistant',
   'A', '2026-12-01T10:02:00Z', '00000000-0000-0000-0000-000000000101'),
  ('00000000-0000-0000-0000-000000000104', '00000000-0000-0000-0000-0000000000d5', 'assistant',
   'B', '2026-12-01T10:04:00Z', '00000000-0000-0000-0000-000000000103'),
  ('00000000-0000-0000-0000-000000000106', '00000000-0000-0000-0000-0000000000d5', 'assistant',
   ' ', '2026-12-01T10:07:00Z', '00000000-0000-0000-0000-000000000105');
)";
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(DATES) + rows);
  const Uuid d5 = id("00000000-0000-0000-0000-0000000000d5");
  // `...106` and `...107` tie on the instant; the larger id is the newer.
  const auto newest = co_await activity::transcript(pool, d5, 3);
  REQUIRE(newest.has_value());
  REQUIRE(newest->first.size() == 3);
  CHECK(newest->first.at(0).id == id("00000000-0000-0000-0000-000000000105"));
  CHECK(newest->first.at(1).id == id("00000000-0000-0000-0000-000000000106"));
  CHECK(newest->first.at(2).id == id("00000000-0000-0000-0000-000000000107"));
  CHECK(newest->second == 4);
  const auto all = co_await activity::transcript(pool, d5, 50);
  REQUIRE(all.has_value());
  CHECK(all->first.size() == 7);
  CHECK(all->second == 0);
  const auto empty =
      co_await activity::transcript(pool, id("00000000-0000-0000-0000-0000000000d6"), 3);
  REQUIRE(empty.has_value());
  CHECK(empty->first.empty());
  CHECK(empty->second == 0);

  const auto turns = co_await activity::substantive_turns(pool, d5);
  REQUIRE(turns.has_value());
  CHECK(*turns == 1);
}

// Two drivers of one turn meet at the instance's lock, which a third transaction holds until both
// have started; the second finds the first's date.
asio::awaitable<void> concurrent_accepts(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const Pool pool = co_await seeded_pool(std::move(url), std::string(INVITED));
  auto holder = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*holder);
  REQUIRE(begun.has_value());
  const auto held =
      co_await events::lock_instance(*holder, id("00000000-0000-0000-0000-0000000000b1"));
  REQUIRE(held.has_value());

  const auto invited = new_date("00000000-0000-0000-0000-0000000000f1", DateDuration::Mid);
  const Timestamp now = at("2026-12-01T10:00:09Z");
  const auto first = start(executor, open_date(pool, invited, now));
  const auto second = start(executor, open_date(pool, invited, now));
  co_await wait_for_lock_wait(pool);
  CHECK_FALSE(first->has_value());
  CHECK_FALSE(second->has_value());
  // Neither holds the parent's row while it waits: the instance's lock comes first.
  auto other = (co_await pool.acquire()).value();
  const auto parent =
      co_await eros::store::query("SELECT 1 FROM engine.chat_sessions WHERE id = "
                                  "'00000000-0000-0000-0000-0000000000d1' FOR UPDATE NOWAIT")
          .execute(*other);
  CHECK(parent.has_value());
  const auto released = co_await eros::store::commit(*holder);
  REQUIRE(released.has_value());
  const auto x = co_await finish(first);
  const auto y = co_await finish(second);
  CHECK(must(x).id == must(y).id);
  CHECK(must(x).sub_session_id == must(y).sub_session_id);

  const auto counts = co_await row<std::tuple<std::int64_t, std::int64_t>>(
      pool, "SELECT (SELECT count(*) FROM engine.activities), (SELECT count(*) FROM "
            "engine.chat_sessions WHERE channel = 'activity')");
  CHECK(counts == std::tuple<std::int64_t, std::int64_t>{1, 1});
}

// An archive in flight holds the parent's row: the date waits for it and then opens nothing.
asio::awaitable<void> accept_waits_for_archive(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const Pool pool = co_await seeded_pool(std::move(url), std::string(INVITED));
  auto archiving = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*archiving);
  REQUIRE(begun.has_value());
  const auto archived =
      co_await eros::store::query("UPDATE engine.chat_sessions SET archived = true WHERE id = "
                                  "'00000000-0000-0000-0000-0000000000d1'")
          .execute(*archiving);
  REQUIRE(archived.has_value());

  const auto accepting = start(
      executor, open_date(pool, new_date("00000000-0000-0000-0000-0000000000f1", DateDuration::Mid),
                          at("2026-12-01T10:00:09Z")));
  co_await wait_for_lock_wait(pool);
  CHECK_FALSE(accepting->has_value());
  const auto committed = co_await eros::store::commit(*archiving);
  REQUIRE(committed.has_value());
  const auto opened = co_await finish(accepting);
  CHECK(opened == std::nullopt);
  const auto dates = co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.activities");
  CHECK(dates == 0);
}

} // namespace

TEST_CASE("repo_activity::date_on_and_reads", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, reads(database.url()));
}

TEST_CASE("repo_activity::accept_opens_one_date_at_a_time", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, accepts(database.url()));
}

TEST_CASE("repo_activity::accept_on_an_archived_parent_opens_nothing", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, accepts_on_an_archived_parent(database.url()));
}

TEST_CASE("repo_activity::claim_settlement_held_stale_released_and_settled", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, settlement(database.url()));
}

TEST_CASE("repo_activity::by_message_ids_carries_the_settlement", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, receipts(database.url()));
}

TEST_CASE("repo_activity::transcript_and_substantive_turns", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, transcripts(database.url()));
}

TEST_CASE("repo_activity::concurrent_accepts_of_one_invitation_open_one_date", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, concurrent_accepts(database.url()));
}

TEST_CASE("repo_activity::accept_waits_for_an_archive_and_then_opens_nothing", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, accept_waits_for_archive(database.url()));
}
