// SPDX-License-Identifier: MIT
#include "eros/store/repo/life_choices.hpp"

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
#include <tuple>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace life_choices = eros::store::repo::life_choices;
using eros::core::Timestamp;
using eros::core::Uuid;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;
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

} // namespace

TEST_CASE("repo_life_choices::kind_wire_strings") { kinds(); }

TEST_CASE("repo_life_choices::reads_and_resolve", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, reads_and_resolve(database.url()));
}
