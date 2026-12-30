// SPDX-License-Identifier: MIT
#include "eros/store/repo/life_choices.hpp"

#include "eros/core/json.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/events.hpp"
#include "support/background.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace life_choices = eros::store::repo::life_choices;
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
using life_choices::LifeChoiceKind;

void kinds() {
  for (const auto& [kind, wire] : std::initializer_list<std::pair<LifeChoiceKind, const char*>>{
           {LifeChoiceKind::AskForSpace, "ask_for_space"},
           {LifeChoiceKind::SleepTogether, "sleep_together"},
           {LifeChoiceKind::FallAsleepTogether, "fall_asleep_together"},
           {LifeChoiceKind::Propose, "propose"},
           {LifeChoiceKind::Confess, "confess"},
           {LifeChoiceKind::PartnerUp, "partner_up"},
           {LifeChoiceKind::BreakUp, "break_up"},
           {LifeChoiceKind::TravelTogether, "travel_together"},
           {LifeChoiceKind::BatheTogether, "bathe_together"},
           {LifeChoiceKind::EatTogether, "eat_together"},
           {LifeChoiceKind::FormalDinner, "formal_dinner"},
           {LifeChoiceKind::BailOut, "bail_out"},
       }) {
    CHECK(life_choices::as_str(kind) == wire);
    CHECK(life_choices::LifeChoiceKind_parse(wire) == kind);
  }
  CHECK(life_choices::LifeChoiceKind_parse("nap") == std::nullopt);
  CHECK(life_choices::user_ask(LifeChoiceKind::SleepTogether) == "sex_together");
  CHECK(life_choices::user_ask(LifeChoiceKind::FallAsleepTogether) == "fall_asleep_together");
  CHECK(life_choices::user_ask(LifeChoiceKind::Propose) == "propose");
  CHECK(life_choices::user_ask(LifeChoiceKind::Confess) == std::nullopt);
}

// `...d1`: a confess asked at 10:00 and pending; a propose ignored at 09:00. `...d2`: a pending
// travel ask asked at 08:00 the day before.
constexpr std::string_view CHOICES = R"(
INSERT INTO engine.life_choices (id, session_id, kind, status, tier_gap, asked_at, resolved_at)
VALUES
  ('00000000-0000-0000-0000-0000000000e1', '00000000-0000-0000-0000-0000000000d1', 'confess',
   'pending', NULL, '2026-12-01T10:00:00Z', NULL),
  ('00000000-0000-0000-0000-0000000000e2', '00000000-0000-0000-0000-0000000000d1', 'propose',
   'ignored', NULL, '2026-12-01T08:00:00Z', '2026-12-01T09:00:00Z'),
  ('00000000-0000-0000-0000-0000000000e3', '00000000-0000-0000-0000-0000000000d2',
   'travel_together', 'pending', NULL, '2026-11-30T08:00:00Z', NULL);
)";

asio::awaitable<void> reads_and_resolve(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(CHOICES));
  const Uuid d1 = id("00000000-0000-0000-0000-0000000000d1");
  const Uuid d2 = id("00000000-0000-0000-0000-0000000000d2");
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  const Uuid b2 = id("00000000-0000-0000-0000-0000000000b2");
  const Uuid confess = id("00000000-0000-0000-0000-0000000000e1");

  const auto pending = co_await life_choices::pending(pool, d1, at("2026-12-01T12:00:00Z"));
  REQUIRE(pending.has_value());
  CHECK(*pending == std::optional(life_choices::LifeChoiceRecord{
                        .id = confess,
                        .session_id = d1,
                        .kind = "confess",
                        .status = "pending",
                        .tier_gap = std::nullopt,
                        .asked_at = at("2026-12-01T10:00:00Z"),
                        .resolved_at = std::nullopt,
                        .message_id = std::nullopt,
                        .event_id = std::nullopt,
                    }));
  // Lapsed after 24 hours.
  const auto lapsed = co_await life_choices::pending(pool, d1, at("2026-12-02T10:00:00Z"));
  REQUIRE(lapsed.has_value());
  CHECK(*lapsed == std::nullopt);

  const auto on_b1 =
      co_await life_choices::pending_for_instance(pool, b1, at("2026-12-01T09:00:00Z"));
  REQUIRE(on_b1.has_value());
  // The confess ask: one asked after the moment still waits. The travel ask has lapsed.
  CHECK(*on_b1);
  const auto on_b1_late =
      co_await life_choices::pending_for_instance(pool, b1, at("2026-12-02T10:00:01Z"));
  REQUIRE(on_b1_late.has_value());
  CHECK_FALSE(*on_b1_late);
  const auto on_b2 =
      co_await life_choices::pending_for_instance(pool, b2, at("2026-12-01T12:00:00Z"));
  REQUIRE(on_b2.has_value());
  CHECK_FALSE(*on_b2);

  const auto anchor = co_await life_choices::streak_anchor(pool, d1);
  REQUIRE(anchor.has_value());
  CHECK(*anchor == std::optional(at("2026-12-01T10:00:00Z")));

  const auto settled = co_await life_choices::settled(pool, d1, LifeChoiceKind::Propose);
  REQUIRE(settled.has_value());
  CHECK(*settled);
  const auto not_settled = co_await life_choices::settled(pool, d1, LifeChoiceKind::Confess);
  REQUIRE(not_settled.has_value());
  CHECK_FALSE(*not_settled);
  const auto since = co_await life_choices::settled_since(pool, d1, LifeChoiceKind::Propose,
                                                          at("2026-12-01T08:59:59Z"));
  REQUIRE(since.has_value());
  CHECK(*since);
  const auto since_late = co_await life_choices::settled_since(pool, d1, LifeChoiceKind::Propose,
                                                               at("2026-12-01T09:00:00Z"));
  REQUIRE(since_late.has_value());
  CHECK_FALSE(*since_late);
  const auto asked = co_await life_choices::asked_since(pool, b1, LifeChoiceKind::TravelTogether,
                                                        at("2026-11-30T08:00:00Z"));
  REQUIRE(asked.has_value());
  CHECK(*asked);
  const auto asked_late = co_await life_choices::asked_since(
      pool, b1, LifeChoiceKind::TravelTogether, at("2026-11-30T08:00:01Z"));
  REQUIRE(asked_late.has_value());
  CHECK_FALSE(*asked_late);
  const auto answered = co_await life_choices::answered_since(pool, d1, LifeChoiceKind::Propose,
                                                              at("2026-12-01T00:00:00Z"));
  REQUIRE(answered.has_value());
  CHECK(*answered);
  const auto unanswered = co_await life_choices::answered_since(pool, d1, LifeChoiceKind::Confess,
                                                                at("2026-12-01T00:00:00Z"));
  REQUIRE(unanswered.has_value());
  CHECK_FALSE(*unanswered);

  // The first answer wins; a late one finds nothing.
  const auto resolved =
      co_await life_choices::resolve(pool, confess, "ignored", at("2026-12-01T11:00:00Z"));
  REQUIRE(resolved.has_value());
  REQUIRE(resolved->has_value());
  CHECK(must(*resolved).status == "ignored");
  CHECK(must(*resolved).resolved_at == std::optional(at("2026-12-01T11:00:00Z")));
  const auto stored = co_await row<std::tuple<std::string, std::optional<Timestamp>>>(
      pool, "SELECT status, resolved_at FROM engine.life_choices WHERE id = "
            "'00000000-0000-0000-0000-0000000000e1'");
  CHECK(stored ==
        std::tuple<std::string, std::optional<Timestamp>>{"ignored", at("2026-12-01T11:00:00Z")});
  const auto lost =
      co_await life_choices::resolve(pool, confess, "accepted", at("2026-12-01T11:00:01Z"));
  REQUIRE(lost.has_value());
  CHECK(*lost == std::nullopt);
  const auto too_late = co_await life_choices::resolve(
      pool, id("00000000-0000-0000-0000-0000000000e3"), "accepted", at("2026-12-01T08:00:00Z"));
  REQUIRE(too_late.has_value());
  CHECK(*too_late == std::nullopt);
  const auto travel_status = co_await row<std::tuple<std::string>>(
      pool, "SELECT status FROM engine.life_choices WHERE id = "
            "'00000000-0000-0000-0000-0000000000e3'");
  CHECK(std::get<0>(travel_status) == "pending");

  // The anchor follows the newest choice's answer, then a newer relationship event.
  const auto resolved_anchor = co_await life_choices::streak_anchor(pool, d1);
  REQUIRE(resolved_anchor.has_value());
  CHECK(*resolved_anchor == std::optional(at("2026-12-01T11:00:00Z")));
  co_await run_script(
      pool, "INSERT INTO engine.companion_affinity (id, session_id, user_id, instance_id) VALUES "
            "('00000000-0000-0000-0000-0000000000aa', '00000000-0000-0000-0000-0000000000d1', "
            "'00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1');"
            "INSERT INTO engine.companion_affinity_events (affinity_id, event_type, created_at) "
            "VALUES ('00000000-0000-0000-0000-0000000000aa', 'relationship', "
            "'2026-12-01T12:00:00Z')");
  const auto event_anchor = co_await life_choices::streak_anchor(pool, d1);
  REQUIRE(event_anchor.has_value());
  CHECK(*event_anchor == std::optional(at("2026-12-01T12:00:00Z")));
  const auto never =
      co_await life_choices::streak_anchor(pool, id("00000000-0000-0000-0000-0000000000d9"));
  REQUIRE(never.has_value());
  CHECK(*never == std::nullopt);

  // Her acceptance of the user's own ask settles the kind, in the session or a date of it.
  co_await run_script(
      pool,
      "INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES "
      "('00000000-0000-0000-0000-0000000000d5', '00000000-0000-0000-0000-0000000000c1', "
      "'00000000-0000-0000-0000-0000000000b1', 'activity');"
      "INSERT INTO engine.activities (session_id, sub_session_id, duration, place, content) "
      "VALUES ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000d5', "
      "'short', 'park', 'walk');"
      "INSERT INTO engine.chat_messages (session_id, role, content, metadata) VALUES "
      "('00000000-0000-0000-0000-0000000000d5', 'user', 'x', "
      "'{\"action\": {\"type\": \"sex_together\", \"response\": \"accept\"}}')");
  const auto by_user = co_await life_choices::settled(pool, d1, LifeChoiceKind::SleepTogether);
  REQUIRE(by_user.has_value());
  CHECK(*by_user);
  const auto other_session =
      co_await life_choices::settled(pool, d2, LifeChoiceKind::SleepTogether);
  REQUIRE(other_session.has_value());
  CHECK_FALSE(*other_session);
}

void rules() {
  using eros::core::StatusAsk;
  CHECK(life_choices::status_ask(LifeChoiceKind::Confess) == StatusAsk::Confess);
  CHECK(life_choices::status_ask(LifeChoiceKind::PartnerUp) == StatusAsk::PartnerUp);
  CHECK(life_choices::status_ask(LifeChoiceKind::Propose) == StatusAsk::Propose);
  CHECK(life_choices::status_ask(LifeChoiceKind::BreakUp) == StatusAsk::BreakUp);
  CHECK(life_choices::status_ask(LifeChoiceKind::SleepTogether) == std::nullopt);
  for (const auto& [kind, romantic] : std::initializer_list<std::pair<LifeChoiceKind, bool>>{
           {LifeChoiceKind::AskForSpace, false},
           {LifeChoiceKind::SleepTogether, true},
           {LifeChoiceKind::FallAsleepTogether, true},
           {LifeChoiceKind::Propose, true},
           {LifeChoiceKind::Confess, true},
           {LifeChoiceKind::PartnerUp, false},
           {LifeChoiceKind::BreakUp, false},
           {LifeChoiceKind::TravelTogether, false},
           {LifeChoiceKind::BatheTogether, true},
           {LifeChoiceKind::EatTogether, false},
           {LifeChoiceKind::FormalDinner, true},
           {LifeChoiceKind::BailOut, false},
       }) {
    INFO(life_choices::as_str(kind));
    CHECK(life_choices::is_romantic(kind) == romantic);
  }

  life_choices::LifeChoiceRecord choice{
      .id = Uuid{},
      .session_id = Uuid{},
      .kind = "confess",
      .status = "pending",
      .tier_gap = std::nullopt,
      .asked_at = at("2026-12-01T10:00:00Z"),
      .resolved_at = std::nullopt,
      .message_id = std::nullopt,
      .event_id = std::nullopt,
  };
  CHECK(choice.expires_at() == at("2026-12-02T10:00:00Z"));
  CHECK(choice.status_at(at("2026-12-02T09:59:59Z")) == "pending");
  CHECK(choice.is_pending(at("2026-12-02T09:59:59Z")));
  CHECK(choice.status_at(at("2026-12-02T10:00:00Z")) == "expired");
  CHECK(!choice.is_pending(at("2026-12-02T10:00:00Z")));
  CHECK(choice.status_at(at("2026-12-02T10:00:01Z")) == "expired");
  choice.status = "accepted";
  CHECK(choice.status_at(at("2026-12-02T10:00:01Z")) == "accepted");
  CHECK(!choice.is_pending(at("2026-12-01T10:00:01Z")));
}

asio::awaitable<void> in_tx(std::string url) {
  const std::string more = R"(
INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   'x');
UPDATE engine.life_choices SET message_id = '00000000-0000-0000-0000-0000000000f1'
  WHERE id = '00000000-0000-0000-0000-0000000000e1';
INSERT INTO engine.persona_events (id, instance_id, session_id, event_key, kind, started_at,
  ends_at) VALUES
  ('00000000-0000-0000-0000-0000000000ee', '00000000-0000-0000-0000-0000000000b1',
   '00000000-0000-0000-0000-0000000000d1', 'k', 'taking_space', '2026-12-01T11:00:00Z',
   '2026-12-01T12:00:00Z');
)";
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(CHOICES) + more);
  const Uuid confess = id("00000000-0000-0000-0000-0000000000e1");
  const Uuid propose = id("00000000-0000-0000-0000-0000000000e2");
  const Uuid message = id("00000000-0000-0000-0000-0000000000f1");
  const Uuid event = id("00000000-0000-0000-0000-0000000000ee");

  const std::vector<Uuid> asked_by{message, id("00000000-0000-0000-0000-0000000000f9")};
  const auto by_message = co_await life_choices::by_message_ids(pool, asked_by);
  REQUIRE(by_message.has_value());
  REQUIRE(by_message->size() == 1);
  CHECK(by_message->front().id == confess);
  const auto by_none = co_await life_choices::by_message_ids(pool, {});
  REQUIRE(by_none.has_value());
  CHECK(by_none->empty());

  // Rolled back with the caller: still pending.
  auto connection = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*connection);
  REQUIRE(begun.has_value());
  const auto resolved = co_await life_choices::resolve_in_tx(*connection, confess, "accepted",
                                                             at("2026-12-01T11:00:00Z"));
  REQUIRE(resolved.has_value());
  CHECK(must(*resolved).status == "accepted");
  const auto rolled_back = co_await eros::store::execute_script(*connection, "ROLLBACK");
  REQUIRE(rolled_back.has_value());
  const auto unanswered = co_await life_choices::get(pool, confess);
  REQUIRE(unanswered.has_value());
  CHECK(must(*unanswered).status == "pending");

  const auto begun_again = co_await eros::store::begin(*connection);
  REQUIRE(begun_again.has_value());
  const auto kept = co_await life_choices::resolve_in_tx(*connection, confess, "accepted",
                                                         at("2026-12-01T11:00:00Z"));
  REQUIRE(kept.has_value());
  const auto set = co_await life_choices::set_event_in_tx(*connection, confess, event);
  REQUIRE(set.has_value());
  const auto committed = co_await eros::store::commit(*connection);
  REQUIRE(committed.has_value());
  const auto stored = co_await life_choices::get(pool, confess);
  REQUIRE(stored.has_value());
  CHECK(must(*stored).status == "accepted");
  CHECK(must(*stored).event_id == std::optional(event));

  const auto set_alone = co_await life_choices::set_event(pool, propose, event);
  REQUIRE(set_alone.has_value());
  const auto proposed = co_await life_choices::get(pool, propose);
  REQUIRE(proposed.has_value());
  CHECK(must(*proposed).event_id == std::optional(event));
  const auto unknown = co_await life_choices::get(pool, id("00000000-0000-0000-0000-0000000000ff"));
  REQUIRE(unknown.has_value());
  CHECK(*unknown == std::nullopt);
}

asio::awaitable<std::optional<life_choices::LifeChoiceRecord>>
ask(Pool pool, LifeChoiceKind kind, std::optional<std::int16_t> tier_gap,
    std::optional<Timestamp> anchor, std::string_view message,
    std::string_view session = "00000000-0000-0000-0000-0000000000d1") {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto asked = co_await life_choices::insert_ask(
      pool, id(session), kind, tier_gap, anchor,
      eros::store::repo::chat::ProactiveInsert{
          .id = id(message),
          .content = "will you?",
          .generation_id = std::nullopt,
          .metadata = eros::core::Value{{"proactive", "life_choice"}},
          .llm_attempts = std::nullopt,
          .gateway_errors = std::nullopt,
      });
  INFO((asked ? std::string() : to_string(asked.error())));
  REQUIRE(asked.has_value());
  co_return std::move(*asked);
}

asio::awaitable<void> asks(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const Uuid d1 = id("00000000-0000-0000-0000-0000000000d1");
  // The anchor the trigger saw is not the session's.
  const auto stale =
      co_await ask(pool, LifeChoiceKind::Confess, std::nullopt, at("2026-12-01T00:00:00Z"),
                   "00000000-0000-0000-0000-0000000000f1");
  CHECK(stale == std::nullopt);
  const auto asked = co_await ask(pool, LifeChoiceKind::AskForSpace, std::int16_t{2}, std::nullopt,
                                  "00000000-0000-0000-0000-0000000000f1");
  REQUIRE(asked.has_value());
  CHECK(must(asked).status == "pending");
  CHECK(must(asked).kind == "ask_for_space");
  CHECK(must(asked).tier_gap == std::optional<std::int16_t>(2));
  CHECK(must(asked).message_id == std::optional(id("00000000-0000-0000-0000-0000000000f1")));
  const auto sent_at = co_await row<std::tuple<Timestamp, std::string>>(
      pool, "SELECT sent_at, assistant_action_type FROM engine.chat_messages");
  CHECK(sent_at == std::tuple<Timestamp, std::string>{must(asked).asked_at, "proactive"});

  // One pending holds the next; once it is answered, the anchor has moved to the answer.
  const auto second = co_await ask(pool, LifeChoiceKind::Confess, std::nullopt,
                                   must(asked).asked_at, "00000000-0000-0000-0000-0000000000f2");
  CHECK(second == std::nullopt);
  const auto answered =
      co_await life_choices::resolve(pool, must(asked).id, "declined", eros::core::utc_now());
  REQUIRE(answered.has_value());
  REQUIRE(answered->has_value());
  const auto old_anchor =
      co_await ask(pool, LifeChoiceKind::Confess, std::nullopt, must(asked).asked_at,
                   "00000000-0000-0000-0000-0000000000f2");
  CHECK(old_anchor == std::nullopt);
  const auto anchor = co_await life_choices::streak_anchor(pool, d1);
  REQUIRE(anchor.has_value());
  const auto next = co_await ask(pool, LifeChoiceKind::Confess, std::nullopt, *anchor,
                                 "00000000-0000-0000-0000-0000000000f2");
  CHECK(next.has_value());

  // A session without an instance asks nothing.
  const auto no_session =
      co_await life_choices::insert_ask(pool, id("00000000-0000-0000-0000-0000000000d9"),
                                        LifeChoiceKind::Confess, std::nullopt, std::nullopt,
                                        eros::store::repo::chat::ProactiveInsert{
                                            .id = Uuid{},
                                            .content = "x",
                                            .generation_id = std::nullopt,
                                            .metadata = eros::core::Value::object(),
                                            .llm_attempts = std::nullopt,
                                            .gateway_errors = std::nullopt,
                                        });
  REQUIRE_FALSE(no_session.has_value());
  CHECK(no_session.error().kind == eros::store::ErrorKind::RowNotFound);
}

// Asks from two sessions of one instance meet at its lock, which a third transaction holds until
// both have started: one lands, and the other leaves no message.
asio::awaitable<void> sibling_asks(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const Pool pool = co_await seeded_pool(std::move(url), "");
  auto holder = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*holder);
  REQUIRE(begun.has_value());
  const auto held = co_await eros::store::repo::events::lock_instance(
      *holder, id("00000000-0000-0000-0000-0000000000b1"));
  REQUIRE(held.has_value());

  const auto first = start(executor, ask(pool, LifeChoiceKind::AskForSpace, std::int16_t{3},
                                         std::nullopt, "00000000-0000-0000-0000-0000000000f1"));
  const auto second = start(executor, ask(pool, LifeChoiceKind::AskForSpace, std::int16_t{3},
                                          std::nullopt, "00000000-0000-0000-0000-0000000000f2",
                                          "00000000-0000-0000-0000-0000000000d2"));
  co_await wait_for_lock_wait(pool);
  CHECK_FALSE(first->has_value());
  CHECK_FALSE(second->has_value());
  const auto released = co_await eros::store::commit(*holder);
  REQUIRE(released.has_value());
  const auto a = co_await finish(first);
  const auto b = co_await finish(second);
  REQUIRE(a.has_value() != b.has_value());

  const auto messages = co_await row<std::tuple<std::int64_t, Uuid>>(
      pool, "SELECT count(*) OVER (), id FROM engine.chat_messages");
  CHECK(messages ==
        std::tuple<std::int64_t, Uuid>{1, id(a ? "00000000-0000-0000-0000-0000000000f1"
                                               : "00000000-0000-0000-0000-0000000000f2")});
  const auto choices =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.life_choices");
  CHECK(choices == 1);
}

} // namespace

TEST_CASE("repo_life_choices::kind_wire_strings") { kinds(); }

TEST_CASE("repo_life_choices::status_asks_romance_and_expiry") { rules(); }

TEST_CASE("repo_life_choices::reads_and_resolve", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, reads_and_resolve(database.url()));
}

TEST_CASE("repo_life_choices::resolve_in_tx_set_event_and_by_message_ids", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, in_tx(database.url()));
}

TEST_CASE("repo_life_choices::insert_ask_waits_for_an_answer", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, asks(database.url()));
}

TEST_CASE("repo_life_choices::concurrent_asks_from_sibling_sessions_land_one", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, sibling_asks(database.url()));
}
