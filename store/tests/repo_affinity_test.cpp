// SPDX-License-Identifier: MIT
#include "eros/store/repo/affinity.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/affinity_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/journal.hpp"
#include "support/background.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace affinity = eros::store::repo::affinity;
namespace journal = eros::store::repo::journal;
using eros::core::Affinity;
using eros::core::AffinityDeltas;
using eros::core::AffinityLine;
using eros::core::AffinityTuning;
using eros::core::AxisGrades;
using eros::core::EndpointLevelReads;
using eros::core::Relationship;
using eros::core::RelationshipStatus;
using eros::core::Timestamp;
using eros::core::Uuid;
using eros::core::Value;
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

Uuid D1() { return id("00000000-0000-0000-0000-0000000000d1"); }
Uuid C1() { return id("00000000-0000-0000-0000-0000000000c1"); }
Uuid B1() { return id("00000000-0000-0000-0000-0000000000b1"); }

// `serde_json::to_value` of a core type.
template <class T> Value to_value(const T& value) {
  eros::core::Json j;
  to_json(j, value);
  Value out(j);
  return out;
}

asio::awaitable<Affinity> fresh(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto made = co_await affinity::load_or_create(pool, D1(), C1(), B1());
  REQUIRE(made.has_value());
  co_return std::move(*made);
}

struct Turn {
  AxisGrades grades{};
  AffinityDeltas rule{};
  Value context = Value::object();
  std::optional<std::string> generation_id;
  EndpointLevelReads levels{};
  std::optional<Value> llm_attempts;
  std::optional<Value> gateway_errors;
  std::optional<Uuid> user_message_id;
  std::vector<AffinityLine> tier_drop;
  double growth_scale = 1.0;
  std::optional<eros::core::tz::Zone> journal_tz;
};

asio::awaitable<affinity::PersistedAffinity> persist(Pool pool, Affinity a, Turn t) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto persisted = co_await affinity::persist_with_event(
      pool, std::move(a), t.grades, t.rule, 1.0, AffinityTuning(), "message", std::move(t.context),
      std::move(t.generation_id), t.levels, std::move(t.llm_attempts), std::move(t.gateway_errors),
      t.user_message_id, std::move(t.tier_drop), t.growth_scale, t.journal_tz);
  INFO((persisted ? std::string() : to_string(persisted.error())));
  REQUIRE(persisted.has_value());
  co_return std::move(*persisted);
}

// The newest event's columns.
using EventRow = std::tuple<std::string, Value, std::optional<Value>, std::optional<Value>,
                            std::optional<Value>, std::optional<Value>, std::optional<Value>,
                            std::optional<Value>, std::optional<std::string>, std::optional<Value>,
                            std::optional<Value>, std::optional<Uuid>, Uuid>;
constexpr std::string_view NEWEST_EVENT =
    "SELECT event_type, deltas, effective_deltas, label_changes, effective_line_deltas, context, "
    "state_before, state_after, generation_id, llm_attempts, gateway_errors, user_message_id, id "
    "FROM engine.companion_affinity_events ORDER BY created_at DESC, id DESC LIMIT 1";

// The stored row's axes, judge levels, tiers, generated lines, balance and clock.
using StoredRow =
    std::tuple<double, double, double, double, double, double, std::int16_t, std::int16_t,
               std::int16_t, std::int16_t, double, double, std::optional<Value>, Timestamp>;
constexpr std::string_view STORED_ROW =
    "SELECT warmth, trust, intrigue, intimacy, patience, tension, warmth_grade, patience_grade, "
    "bond_tier, chem_tier, bond, chemistry, pending_deltas, updated_at FROM "
    "engine.companion_affinity";

asio::awaitable<void> loads(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const auto none = co_await affinity::load(pool, D1());
  REQUIRE(none.has_value());
  CHECK(*none == std::nullopt);

  const Affinity made = co_await fresh(pool);
  // A fresh row is the column defaults: what `Affinity::unrecorded` holds.
  Affinity expected = Affinity::unrecorded();
  expected.id = made.id;
  expected.session_id = D1();
  expected.user_id = C1();
  expected.instance_id = B1();
  expected.created_at = made.created_at;
  expected.updated_at = made.updated_at;
  // The endpoint defaults are Postgres numeric arithmetic; the core's are float.
  CHECK(std::abs(made.warmth - expected.warmth) < 1e-9);
  CHECK(std::abs(made.patience - expected.patience) < 1e-9);
  expected.warmth = made.warmth;
  expected.patience = made.patience;
  CHECK(made == expected);
  const Affinity again = co_await fresh(pool);
  CHECK(again == made);
  const auto loaded = co_await affinity::load(pool, D1());
  REQUIRE(loaded.has_value());
  CHECK(*loaded == std::optional(made));
  const auto count =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.companion_affinity");
  CHECK(count == 1);

  // The row, read and converted.
  const auto stored = co_await row<std::tuple<std::string, std::optional<Timestamp>>>(
      pool, "SELECT relationship_status, cold_war_since FROM engine.companion_affinity");
  CHECK(stored == std::tuple<std::string, std::optional<Timestamp>>{"none", std::nullopt});
  affinity::AffinityRow r;
  r.id = made.id;
  r.session_id = D1();
  r.user_id = C1();
  r.instance_id = B1();
  r.relationship_status = "dating";
  r.cold_war_since = at("2026-12-01T00:00:00Z");
  const Affinity converted = affinity::to_domain(r);
  CHECK(converted.relationship == eros::core::Relationship{eros::core::RelationshipStatus::Dating,
                                                           at("2026-12-01T00:00:00Z")});
  r.relationship_status = "married";
  CHECK_THROWS_AS(r.into_domain(), std::logic_error);

  // Only a live session gets a row.
  co_await run_script(pool, "UPDATE engine.chat_sessions SET archived = true WHERE id = "
                            "'00000000-0000-0000-0000-0000000000d2'");
  const Uuid d2 = id("00000000-0000-0000-0000-0000000000d2");
  const auto archived = co_await affinity::load_or_create_if_live(pool, d2, C1(), B1());
  REQUIRE(archived.has_value());
  CHECK(*archived == std::nullopt);
  const auto live = co_await affinity::load_or_create_if_live(pool, D1(), C1(), B1());
  REQUIRE(live.has_value());
  CHECK(*live == std::optional(made));
  const auto still_one =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.companion_affinity");
  CHECK(still_one == 1);
  co_await run_script(pool, "UPDATE engine.chat_sessions SET archived = false WHERE id = "
                            "'00000000-0000-0000-0000-0000000000d2'");
  const auto created = co_await affinity::load_or_create_if_live(pool, d2, C1(), B1());
  REQUIRE(created.has_value());
  REQUIRE(created->has_value());
  CHECK(must(*created).session_id == d2);
}

asio::awaitable<void> graded(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(
      std::move(url),
      "INSERT INTO engine.llm_generations (generation_id, task) VALUES ('gen-1', 'eval');"
      "INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES "
      "('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000d1', 'user', "
      "'hi');");
  const Affinity start = co_await fresh(pool);
  const AffinityTuning tuning{};
  const auto tokyo = eros::core::tz::Zone::from_name("Asia/Tokyo").value();

  // A graded turn: trust and intrigue +2, a rule nudge lifting both bond axes past tier 1, the
  // judge's levels, the audit trio and the user message.
  Turn turn;
  turn.grades = AxisGrades{.trust = 2, .intrigue = 2, .intimacy = 0, .tension = 0};
  turn.rule = AffinityDeltas{.trust = 0.1, .intrigue = 0.1};
  turn.context = Value{{"source", "test"}, {"effective_grades", 1}, {"tier_drop", "x"}};
  turn.generation_id = "gen-1";
  turn.levels = EndpointLevelReads{.warmth = 5, .patience = 1};
  turn.llm_attempts = Value::array({Value{{"model", "a"}}});
  turn.gateway_errors = Value::array();
  turn.user_message_id = id("00000000-0000-0000-0000-0000000000f1");
  turn.journal_tz = tokyo;
  const auto day_before = journal::local_date(eros::core::utc_now(), tokyo);
  const auto first = co_await persist(pool, start, turn);
  const auto day_after = journal::local_date(eros::core::utc_now(), tokyo);
  const Affinity& a = first.affinity;
  CHECK_FALSE(first.chem_fell);

  // The pipeline on the fresh snapshot: decay is a no-op on empty lines.
  const auto outcome = eros::core::grade_turn(start, turn.grades, turn.rule,
                                              eros::core::PendingDeltas(), 1.0, tuning);
  CHECK(a.trust == outcome.committed.trust);
  CHECK(a.intrigue == outcome.committed.intrigue);
  CHECK(a.intimacy == 0.0);
  CHECK(a.warmth_grade == 3); // clamped
  CHECK(a.patience_grade == 1);
  REQUIRE(a.bond_label() != start.bond_label());

  const auto stored = co_await row<StoredRow>(pool, std::string(STORED_ROW));
  CHECK(stored == StoredRow{a.warmth, a.trust, a.intrigue, a.intimacy, a.patience, a.tension, 3, 1,
                            a.bond_tier_signed(), a.chem_tier_signed(), a.bond_score(),
                            a.chemistry_score(), to_value(outcome.pending), a.updated_at});
  const auto loaded = co_await affinity::load(pool, D1());
  REQUIRE(loaded.has_value());
  CHECK(*loaded == std::optional(a));

  const auto event = co_await row<EventRow>(pool, std::string(NEWEST_EVENT));
  const auto& [type, deltas, effective, labels, lines, context, before, after, gen, attempts,
               errors, user_message, event_id] = event;
  CHECK(type == "message");
  CHECK(deltas == to_value(outcome.raw));
  const auto changes = eros::core::diff_labels(start, a);
  CHECK(labels == std::optional(to_value(must(changes))));
  CHECK(lines ==
        std::optional(Value{{"bond", a.bond_score() - start.bond_score()}, {"chemistry", 0.0}}));
  CHECK(gen == std::optional<std::string>("gen-1"));
  CHECK(attempts == turn.llm_attempts);
  CHECK(errors == std::optional(Value::array()));
  CHECK(user_message == turn.user_message_id);

  REQUIRE(context.has_value());
  const Value& ctx = must(context);
  CHECK(ctx["source"] == "test");
  CHECK_FALSE(ctx.contains("effective_grades"));
  CHECK_FALSE(ctx.contains("tier_drop"));
  CHECK_FALSE(ctx.contains("growth_scale"));
  CHECK_FALSE(ctx.contains("capped"));
  CHECK_FALSE(ctx.contains("cross_penalty_assessed"));
  CHECK(ctx["grades"] == Value{{"trust", 2}, {"intrigue", 2}, {"intimacy", 0}, {"tension", 0}});
  CHECK(ctx["pending_after"] == to_value(outcome.pending));
  CHECK(ctx["warmth_grade"] == 5); // the judge's read, unclamped
  CHECK(ctx["patience_grade"] == 1);
  CHECK(ctx["boost_warmth"] == eros::core::endpoint_boost(a.chemistry_score()));
  CHECK(ctx["boost_patience"] == eros::core::endpoint_boost(a.bond_score()));
  CHECK(ctx["decay_factor"].get<double>() <= 1.0);
  CHECK(ctx["decay_factor"].get<double>() > 0.99);
  CHECK(ctx["units"] == Value{{"bond", tuning.grade_unit_bond}, {"chem", tuning.grade_unit_chem}});

  REQUIRE(before.has_value());
  REQUIRE(after.has_value());
  // Within a row, `state_after - state_before` is `effective_deltas`.
  const auto delta = [&](const char* axis) {
    return must(after)[axis].get<double>() - must(before)[axis].get<double>();
  };
  CHECK(effective == std::optional(to_value(AffinityDeltas{
                         .warmth = delta("warmth"),
                         .trust = delta("trust"),
                         .intrigue = delta("intrigue"),
                         .intimacy = delta("intimacy"),
                         .patience = delta("patience"),
                         .tension = delta("tension"),
                     })));
  CHECK(must(after)["warmth"] == a.warmth);
  CHECK(must(after)["patience"] == a.patience);
  CHECK(must(after)["trust"] == a.trust);
  CHECK(must(after)["bond"] == a.bond_score());
  CHECK(must(after)["bond_tier"] == a.bond_tier_signed());
  CHECK(must(after)["warmth_grade"] == 3);
  CHECK(must(after)["ghost_streak"] == 0);
  CHECK(must(after)["updated_at"] == eros::core::format_rfc3339(a.updated_at));
  CHECK(must(before)["trust"] == 0.0);
  CHECK(must(before)["updated_at"] == eros::core::format_rfc3339(start.updated_at));
  CHECK(must(before).size() == 15);
  CHECK(must(after).size() == 15);

  // The first reach of the new bond label, pointing at the event, dated in Tokyo.
  using Tier = std::tuple<eros::core::NaiveDate, std::string, std::string, std::optional<Uuid>>;
  const auto tier =
      co_await row<Tier>(pool, "SELECT occurred_on, dedup_key, summary, affinity_event_id FROM "
                               "engine.relationship_journal WHERE kind = 'tier_reached'");
  const auto& [on, key, summary, pointer] = tier;
  CHECK((on == day_before || on == day_after));
  CHECK(key == "bond:" + std::string(as_key(a.bond_label())));
  CHECK(summary == "你们的关系到了「" + std::string(zh(a.bond_label())) + "」");
  CHECK(pointer == std::optional(event_id));

  // A slowed turn with a caller context that is no object: positive line deltas at half speed.
  Turn slowed;
  slowed.rule = AffinityDeltas{.trust = 0.1, .intimacy = 0.6, .tension = 0.6};
  slowed.context = Value("hi");
  slowed.growth_scale = 0.5;
  const auto second = co_await persist(pool, a, slowed);
  // Bond now sits above tier 1, whose damping the rule nudge takes before the halving.
  const double undamped =
      eros::core::grade_turn(a, AxisGrades(), slowed.rule, outcome.pending, 1.0, tuning)
          .committed.trust;
  CHECK(std::abs((second.affinity.trust - a.trust) - (0.5 * undamped)) < 1e-9);
  CHECK(second.affinity.intimacy > 0.2999);
  CHECK(second.affinity.intimacy < 0.3001);
  REQUIRE(second.affinity.chem_tier() >= 2);
  CHECK_FALSE(second.chem_fell);
  const auto slowed_event = co_await row<EventRow>(pool, std::string(NEWEST_EVENT));
  const Value slowed_ctx = std::get<5>(slowed_event).value_or(Value());
  CHECK(slowed_ctx["caller"] == "hi");
  CHECK(slowed_ctx["growth_scale"] == 0.5);
  CHECK_FALSE(slowed_ctx.contains("tier_drop"));
  CHECK_FALSE(slowed_ctx.contains("warmth_grade"));
  CHECK(std::get<8>(slowed_event) == std::nullopt);
  CHECK(std::get<11>(slowed_event) == std::nullopt);
  // Chemistry's first reach, dated in UTC.
  const auto chem_reach = co_await scalar<std::int64_t>(
      pool, "SELECT count(*) FROM engine.relationship_journal WHERE dedup_key = 'chemistry:" +
                std::string(as_key(second.affinity.chemistry_label())) + "'");
  CHECK(chem_reach == 1);

  // Both lines refused at once read `both`; a null context is an empty object.
  Turn both;
  both.context = Value(nullptr);
  both.tier_drop = {AffinityLine::Bond, AffinityLine::Chemistry};
  const auto third = co_await persist(pool, second.affinity, both);
  const auto both_event = co_await row<EventRow>(pool, std::string(NEWEST_EVENT));
  const Value both_ctx = std::get<5>(both_event).value_or(Value());
  CHECK(both_ctx["tier_drop"] == "both");
  CHECK_FALSE(both_ctx.contains("caller"));
  // Each line lands one tier below where it stood: chemistry fell by label.
  CHECK(third.affinity.chem_tier_signed() == second.affinity.chem_tier_signed() - 1);
  CHECK(third.chem_fell);
  // Both lines fell back below their first reach within 24 hours: those rows are taken back.
  CHECK(rank(third.affinity.bond_label()) < rank(a.bond_label()));
  const auto tiers = co_await scalar<std::int64_t>(
      pool, "SELECT count(*) FROM engine.relationship_journal WHERE kind = 'tier_reached'");
  CHECK(tiers == 0);
  const auto events =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.companion_affinity_events");
  CHECK(events == 3);
}

// Judged and unjudged events of session `...d1`'s row `...aa`, and a cut-off message.
constexpr std::string_view EVENTS = R"(
INSERT INTO engine.companion_affinity (id, session_id, user_id, instance_id) VALUES
  ('00000000-0000-0000-0000-0000000000aa', '00000000-0000-0000-0000-0000000000d1',
   '00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1');
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000d1', 'user', 'x',
   '2026-12-01T10:30:00Z');
INSERT INTO engine.llm_generations (generation_id, task) VALUES
  ('g1', 'eval'), ('g2', 'eval'), ('g4', 'eval'), ('g5', 'eval'), ('g6', 'eval');
INSERT INTO engine.companion_affinity_events
  (id, affinity_id, event_type, generation_id, context, state_after, created_at) VALUES
  ('00000000-0000-0000-0000-000000000e01', '00000000-0000-0000-0000-0000000000aa', 'message',
   'g1', '{"affinity_reason": "kind words"}',
   '{"warmth": 0.5, "patience": 0.25, "patience_grade": 1}', '2026-12-01T10:00:00Z'),
  ('00000000-0000-0000-0000-000000000e02', '00000000-0000-0000-0000-0000000000aa', 'message',
   'g2', '{"affinity_reason": "  "}', '{"warmth": 0.75, "patience": 0.5}',
   '2026-12-01T11:00:00Z'),
  ('00000000-0000-0000-0000-000000000e03', '00000000-0000-0000-0000-0000000000aa', 'message',
   NULL, '{}', '{"warmth": 0.9, "patience": 0.9}', '2026-12-01T12:00:00Z'),
  ('00000000-0000-0000-0000-000000000e04', '00000000-0000-0000-0000-0000000000aa', 'message',
   'g4', '{"eval_skip_reason": "short_user_msg"}', '{"warmth": 0.9, "patience": 0.9}',
   '2026-12-01T12:30:00Z'),
  ('00000000-0000-0000-0000-000000000e05', '00000000-0000-0000-0000-0000000000aa', 'gift',
   'g5', '{"affinity_reason": "flowers"}', '{"warmth": 0.9, "patience": 0.9}',
   '2026-12-01T09:00:00Z'),
  ('00000000-0000-0000-0000-000000000e06', '00000000-0000-0000-0000-0000000000aa', 'message',
   'g6', '{"affinity_reason": "late"}', '{"warmth": 0.1}', '2026-12-01T13:00:00Z'),
  ('00000000-0000-0000-0000-000000000e07', '00000000-0000-0000-0000-0000000000aa',
   'relationship', NULL, '{"from": "none", "to": "none", "cold_war": "entered"}', NULL,
   '2026-12-01T14:00:00Z');
)";

asio::awaitable<void> reads(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(EVENTS));
  const auto judged = co_await affinity::last_judged_endpoints(pool, D1(), std::nullopt, 10);
  REQUIRE(judged.has_value());
  CHECK(*judged == std::vector<affinity::JudgedEndpoints>{{0.75, 0.5, 2}, {0.5, 0.25, 1}});
  const auto after_first =
      co_await affinity::last_judged_endpoints(pool, D1(), at("2026-12-01T10:00:00Z"), 10);
  REQUIRE(after_first.has_value());
  CHECK(*after_first == std::vector<affinity::JudgedEndpoints>{{0.75, 0.5, 2}});
  const auto limited = co_await affinity::last_judged_endpoints(pool, D1(), std::nullopt, 1);
  REQUIRE(limited.has_value());
  CHECK(limited->size() == 1);

  // A cold war moves no status.
  const auto unchanged = co_await affinity::latest_status_change(pool, D1());
  REQUIRE(unchanged.has_value());
  CHECK(*unchanged == std::nullopt);
  co_await run_script(pool, "INSERT INTO engine.companion_affinity_events (affinity_id, "
                            "event_type, context, created_at) VALUES "
                            "('00000000-0000-0000-0000-0000000000aa', 'relationship', "
                            "'{\"from\": \"none\", \"to\": \"dating\"}', '2026-12-02T00:00:00Z')");
  const auto changed = co_await affinity::latest_status_change(pool, D1());
  REQUIRE(changed.has_value());
  CHECK(*changed == std::optional(at("2026-12-02T00:00:00Z")));

  // Before 10:30: the gift's and the first turn's reasons, newest first; blanks skipped.
  const auto reasons = co_await affinity::recent_emotional_reasons(
      pool, D1(), id("00000000-0000-0000-0000-0000000000f1"), 10);
  REQUIRE(reasons.has_value());
  CHECK(*reasons == std::vector<std::string>{"kind words", "flowers"});
  const auto no_cutoff = co_await affinity::recent_emotional_reasons(
      pool, D1(), id("00000000-0000-0000-0000-0000000000f9"), 10);
  REQUIRE(no_cutoff.has_value());
  CHECK(no_cutoff->empty());
  const auto newest = co_await affinity::recent_reasons(pool, D1(), 2);
  REQUIRE(newest.has_value());
  CHECK(*newest == std::vector<std::string>{"late", "kind words"});

  // The clause is monotonic in state time.
  const auto set =
      co_await affinity::set_feeling_clause(pool, D1(), "warm", at("2026-12-01T12:00:00Z"));
  REQUIRE(set.has_value());
  const auto stale =
      co_await affinity::set_feeling_clause(pool, D1(), "stale", at("2026-12-01T11:00:00Z"));
  REQUIRE(stale.has_value());
  using Clause = std::tuple<std::optional<std::string>, std::optional<Timestamp>>;
  const auto clause = co_await row<Clause>(
      pool, "SELECT feeling_clause, feeling_clause_at FROM engine.companion_affinity");
  CHECK(clause == Clause{"warm", at("2026-12-01T12:00:00Z")});
  const auto same =
      co_await affinity::set_feeling_clause(pool, D1(), "warmer", at("2026-12-01T12:00:00Z"));
  REQUIRE(same.has_value());
  const auto replaced = co_await row<Clause>(
      pool, "SELECT feeling_clause, feeling_clause_at FROM engine.companion_affinity");
  CHECK(replaced == Clause{"warmer", at("2026-12-01T12:00:00Z")});
}

asio::awaitable<void> cold_war(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const auto no_row = co_await affinity::set_cold_war(pool, D1(), true, at("2026-12-01T00:00:00Z"));
  REQUIRE(no_row.has_value());
  CHECK_FALSE(*no_row);

  const Affinity a = co_await fresh(pool);
  const auto started =
      co_await affinity::set_cold_war(pool, D1(), true, at("2026-12-01T00:00:00Z"));
  REQUIRE(started.has_value());
  CHECK(*started);
  const auto repeat = co_await affinity::set_cold_war(pool, D1(), true, at("2026-12-02T00:00:00Z"));
  REQUIRE(repeat.has_value());
  CHECK_FALSE(*repeat);
  using Rel = std::tuple<std::string, std::optional<Timestamp>, Timestamp>;
  const auto on = co_await row<Rel>(pool, "SELECT relationship_status, cold_war_since, "
                                          "updated_at FROM engine.companion_affinity");
  CHECK(on == Rel{"none", at("2026-12-01T00:00:00Z"), a.updated_at});
  using Ev = std::tuple<Value, Value, std::optional<Value>, std::optional<Uuid>>;
  const auto entered = co_await row<Ev>(
      pool, "SELECT context, deltas, state_after, user_message_id FROM "
            "engine.companion_affinity_events WHERE event_type = 'relationship' ORDER BY "
            "created_at LIMIT 1");
  CHECK(entered == Ev{Value{{"from", "none"}, {"to", "none"}, {"cold_war", "entered"}},
                      Value::object(), std::nullopt, std::nullopt});
  const auto loaded = co_await affinity::load(pool, D1());
  REQUIRE(loaded.has_value());
  REQUIRE(loaded->has_value());
  CHECK(must(*loaded).relationship.cold_war());

  const auto ended = co_await affinity::set_cold_war(pool, D1(), false, at("2026-12-03T00:00:00Z"));
  REQUIRE(ended.has_value());
  CHECK(*ended);
  const auto off = co_await row<Rel>(pool, "SELECT relationship_status, cold_war_since, "
                                           "updated_at FROM engine.companion_affinity");
  CHECK(off == Rel{"none", std::nullopt, a.updated_at});
  const auto contexts = co_await scalar<std::string>(
      pool, "SELECT string_agg(context->>'cold_war', ',' ORDER BY created_at, id) FROM "
            "engine.companion_affinity_events");
  CHECK(contexts == "entered,ended");
  const auto status = co_await affinity::latest_status_change(pool, D1());
  REQUIRE(status.has_value());
  CHECK(*status == std::nullopt);
}

// The ghost event's columns.
using GhostRow = std::tuple<Value, Value, Value, Value, Value, Value, std::optional<Uuid>>;

// Two ghosts count up from the stored row, not from the caller's copy; each event moves no axis,
// snapshots the row and points at the message.
asio::awaitable<void> ghosts(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(
      std::move(url), "INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES "
                      "('00000000-0000-0000-0000-000000000001', "
                      "'00000000-0000-0000-0000-0000000000d1', 'user', 'a');");
  Affinity held = co_await fresh(pool);
  co_await run_script(pool, "UPDATE engine.companion_affinity SET trust = 0.4");
  held.trust = 0.9;

  const auto first = co_await affinity::record_ghost(pool, held, std::nullopt);
  REQUIRE(first.has_value());
  CHECK(first->ghost_streak == 1);
  CHECK(first->total_ghosts == 1);
  CHECK(first->last_ghost_at.has_value());
  CHECK(first->trust == 0.4);

  const auto message = id("00000000-0000-0000-0000-000000000001");
  const auto second = co_await affinity::record_ghost(pool, held, message);
  REQUIRE(second.has_value());
  CHECK(second->ghost_streak == 2);
  CHECK(second->total_ghosts == 2);
  const auto stored = co_await affinity::load(pool, D1());
  REQUIRE(stored.has_value());
  CHECK(must(*stored) == *second);

  const auto event = co_await row<GhostRow>(
      pool, "SELECT deltas, effective_deltas, effective_line_deltas, context, state_before, "
            "state_after, user_message_id FROM engine.companion_affinity_events WHERE event_type "
            "= 'ghost' ORDER BY created_at DESC, id DESC LIMIT 1");
  CHECK(std::get<0>(event) == Value::object());
  CHECK(std::get<1>(event) == to_value(AffinityDeltas{}));
  CHECK(std::get<2>(event) == Value{{"bond", 0.0}, {"chemistry", 0.0}});
  CHECK(std::get<3>(event) == Value::object());
  CHECK(std::get<4>(event)["ghost_streak"] == 1);
  CHECK(std::get<4>(event)["trust"] == 0.4);
  CHECK(std::get<5>(event)["ghost_streak"] == 2);
  CHECK(std::get<5>(event)["trust"] == 0.4);
  CHECK(std::get<6>(event) == message);

  // A message that is no row fails the insert, and the counters with it.
  const auto unknown =
      co_await affinity::record_ghost(pool, held, id("00000000-0000-0000-0000-0000000000ff"));
  CHECK_FALSE(unknown.has_value());
  const auto count =
      co_await scalar<std::int32_t>(pool, "SELECT total_ghosts FROM engine.companion_affinity");
  CHECK(count == 2);
}

// Puts the row of `...d1` at these line axes with this balance, as of now.
asio::awaitable<void> put(Pool pool, double trust, double intrigue, double intimacy, double tension,
                          std::string pending) {
  co_await run_script(
      pool, std::format("UPDATE engine.companion_affinity SET trust = {}, intrigue = {}, intimacy "
                        "= {}, tension = {}, pending_deltas = '{}', updated_at = now();",
                        trust, intrigue, intimacy, tension, pending));
}

constexpr std::string_view BUFFERED =
    R"({"trust": 0.01, "intrigue": 0.01, "intimacy": 0.02, "tension": 0.02})";

// Within `epsilon`: the time between a write and the read decays what is stored.
bool near(double a, double b, double epsilon) { return std::abs(a - b) < epsilon; }

double number(const Value& object, const char* key) { return object.at(key).get<double>(); }

asio::awaitable<std::vector<affinity::AffinityEventRow>>
events_of(Pool pool, std::optional<std::string> event_type) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto rows = co_await affinity::list_events(pool, D1(), 10, 0, std::move(event_type));
  REQUIRE(rows.has_value());
  co_return std::move(*rows);
}

asio::awaitable<void> choice_drops(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  co_await fresh(pool);
  // Chemistry 0.80 is tier 4; bond 0.10 is tier 1.
  co_await put(pool, 0.10, 0.10, 0.9, 0.7, std::string(BUFFERED));
  const Uuid choice = id("00000000-0000-0000-0000-0000000000e1");
  const std::vector<AffinityLine> both{AffinityLine::Bond, AffinityLine::Chemistry};
  const auto dropped = co_await affinity::persist_life_choice_drop(pool, D1(), choice, "accept",
                                                                   both, AffinityTuning());
  REQUIRE(dropped.has_value());
  const Affinity& after = dropped->affinity;
  CHECK(dropped->chem_fell);
  CHECK(after.chem_tier() == 3);
  CHECK(after.bond_tier_signed() == -1);
  CHECK(near(after.chemistry_score(), eros::core::tier_drop_target(AffinityLine::Chemistry, 0.80),
             1e-3));
  CHECK(near(after.bond_score(), eros::core::tier_drop_target(AffinityLine::Bond, 0.10), 1e-3));
  const auto stored = co_await affinity::load(pool, D1());
  REQUIRE(stored.has_value());
  CHECK(*stored == std::optional(after));
  const auto pending =
      co_await scalar<Value>(pool, "SELECT pending_deltas FROM engine.companion_affinity");
  for (const char* axis : {"trust", "intrigue", "intimacy", "tension"}) {
    INFO(axis);
    CHECK(number(pending, axis) == 0.0);
  }

  // One event, no turn; its deltas are its snapshots' difference.
  const auto events = co_await events_of(pool, std::nullopt);
  REQUIRE(events.size() == 1);
  const affinity::AffinityEventRow& e = events.front();
  CHECK(e.event_type == "life_choice");
  CHECK(e.user_message_id == std::nullopt);
  CHECK(std::optional(e.deltas) == e.effective_deltas);
  for (const char* axis : {"warmth", "trust", "intrigue", "intimacy", "patience", "tension"}) {
    INFO(axis);
    CHECK(near(number(e.deltas, axis),
               number(must(e.state_after), axis) - number(must(e.state_before), axis), 1e-12));
  }
  CHECK(must(e.state_before)["chem_tier"] == 4);
  CHECK(must(e.state_after)["chem_tier"] == 3);
  CHECK(near(number(must(e.effective_line_deltas), "bond"),
             number(must(e.state_after), "bond") - number(must(e.state_before), "bond"), 1e-12));
  CHECK(must(e.label_changes).contains("chemistry"));
  const auto context =
      co_await scalar<Value>(pool, "SELECT context FROM engine.companion_affinity_events");
  CHECK(context == Value{{"life_choice", "accept"}, {"choice_id", choice.to_string()}});
  const auto turn = co_await affinity::latest_turn_event(pool, D1());
  REQUIRE(turn.has_value());
  CHECK(*turn == std::nullopt);

  // One line alone, in the caller's transaction, rolled back with it.
  co_await put(pool, 0.10, 0.10, 0.9, 0.7, std::string(BUFFERED));
  auto connection = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*connection);
  REQUIRE(begun.has_value());
  const std::vector<AffinityLine> chemistry{AffinityLine::Chemistry};
  const auto alone = co_await affinity::persist_life_choice_drop_in_tx(
      *connection, D1(), choice, "decline", chemistry, AffinityTuning());
  REQUIRE(alone.has_value());
  CHECK(alone->affinity.bond_tier_signed() == 1);
  CHECK(alone->affinity.chem_tier() == 3);
  const auto rolled_back = co_await eros::store::execute_script(*connection, "ROLLBACK");
  REQUIRE(rolled_back.has_value());
  const auto kept = co_await affinity::load(pool, D1());
  REQUIRE(kept.has_value());
  CHECK(must(*kept).chem_tier() == 4);

  // From tier 1 into tier -1 the label stays: no fall. No row, no drop.
  co_await put(pool, 0.0, 0.0, 0.1, 0.1, "{}");
  const auto same_label = co_await affinity::persist_life_choice_drop(pool, D1(), choice, "decline",
                                                                      chemistry, AffinityTuning());
  REQUIRE(same_label.has_value());
  CHECK(same_label->affinity.chem_tier_signed() == -1);
  CHECK_FALSE(same_label->chem_fell);
  const auto no_row =
      co_await affinity::persist_life_choice_drop(pool, id("00000000-0000-0000-0000-0000000000d9"),
                                                  choice, "decline", chemistry, AffinityTuning());
  REQUIRE_FALSE(no_row.has_value());
  CHECK(no_row.error().kind == eros::store::ErrorKind::RowNotFound);
}

// `write_relationship_in_tx` from the locked row's own status, in a transaction of its own.
asio::awaitable<affinity::RelationshipWrite> move_to(Pool pool, Relationship to,
                                                     affinity::RelationshipCause cause) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*connection);
  REQUIRE(begun.has_value());
  const auto from = co_await affinity::relationship_for_update_in_tx(*connection, D1());
  REQUIRE(from.has_value());
  const auto wrote = co_await affinity::write_relationship_in_tx(*connection, D1(), must(*from), to,
                                                                 cause, AffinityTuning());
  INFO((wrote ? std::string() : to_string(wrote.error())));
  REQUIRE(wrote.has_value());
  const auto committed = co_await eros::store::commit(*connection);
  REQUIRE(committed.has_value());
  co_return *wrote;
}

Relationship standing(RelationshipStatus s) {
  return Relationship{.status = s, .cold_war_since = std::nullopt};
}

asio::awaitable<void> relationships(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(
      std::move(url), "INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES "
                      "('00000000-0000-0000-0000-0000000000f1', "
                      "'00000000-0000-0000-0000-0000000000d1', 'user', 'x');");
  using Cause = affinity::RelationshipCause;
  const Uuid choice = id("00000000-0000-0000-0000-0000000000e1");
  const Uuid message = id("00000000-0000-0000-0000-0000000000f1");
  {
    auto connection = (co_await pool.acquire()).value();
    const auto none = co_await affinity::relationship_for_update_in_tx(*connection, D1());
    REQUIRE(none.has_value());
    CHECK(*none == std::nullopt);
    const auto unwritten = co_await affinity::write_relationship_in_tx(
        *connection, D1(), standing(RelationshipStatus::Dating), standing(RelationshipStatus::Ex),
        Cause{Cause::Streak{}}, AffinityTuning());
    REQUIRE(unwritten.has_value());
    CHECK(*unwritten == affinity::RelationshipWrite{});
  }
  co_await fresh(pool);
  co_await put(pool, 0.5, 0.3, 0.9, 0.7, std::string(BUFFERED));
  co_await run_script(pool,
                      "UPDATE engine.companion_affinity SET updated_at = now() - interval '1 day'");
  const auto clock =
      co_await scalar<Timestamp>(pool, "SELECT updated_at FROM engine.companion_affinity");

  // Her confession accepted: the row, one event naming the choice, and no axis moved.
  const auto dating =
      co_await move_to(pool, standing(RelationshipStatus::Dating), Cause{Cause::Choice{choice}});
  CHECK(dating == affinity::RelationshipWrite{.wrote = true, .chem_fell = false});
  const auto repeat =
      co_await move_to(pool, standing(RelationshipStatus::Dating), Cause{Cause::Choice{choice}});
  CHECK(repeat == affinity::RelationshipWrite{});
  const auto together = co_await affinity::load(pool, D1());
  REQUIRE(together.has_value());
  CHECK(must(*together).relationship == standing(RelationshipStatus::Dating));
  CHECK(must(*together).updated_at == clock);
  CHECK(must(*together).intimacy == 0.9);
  const auto confessed =
      co_await scalar<Value>(pool, "SELECT context FROM engine.companion_affinity_events");
  CHECK(confessed == Value{{"from", "none"}, {"to", "dating"}, {"choice_id", choice.to_string()}});

  // The user's break-up accepted, from chemistry tier 4: it lands at the break-up score.
  co_await put(pool, 0.5, 0.3, 0.9, 0.7, std::string(BUFFERED));
  co_await run_script(pool, "UPDATE engine.companion_affinity SET cold_war_since = "
                            "'2026-12-01T00:00:00Z'; DELETE FROM engine.companion_affinity_events");
  const auto broke_up =
      co_await move_to(pool, standing(RelationshipStatus::Ex), Cause{Cause::UserMessage{message}});
  CHECK(broke_up == affinity::RelationshipWrite{.wrote = true, .chem_fell = true});
  const auto parted = co_await affinity::load(pool, D1());
  REQUIRE(parted.has_value());
  const Affinity& ex = must(*parted);
  CHECK(ex.relationship == standing(RelationshipStatus::Ex));
  CHECK(ex.intimacy == eros::core::BREAK_UP_CHEMISTRY);
  CHECK(ex.tension == eros::core::BREAK_UP_CHEMISTRY);
  CHECK(ex.chem_tier_signed() == -1);
  CHECK(ex.updated_at > clock);
  const auto pending =
      co_await scalar<Value>(pool, "SELECT pending_deltas FROM engine.companion_affinity");
  CHECK(number(pending, "intimacy") == 0.0);
  CHECK(number(pending, "tension") == 0.0);
  CHECK(number(pending, "trust") == 0.01);
  const auto events = co_await events_of(pool, "relationship");
  REQUIRE(events.size() == 1);
  const affinity::AffinityEventRow& e = events.front();
  CHECK(e.user_message_id == std::optional(message));
  CHECK(std::optional(e.deltas) == e.effective_deltas);
  CHECK(number(e.deltas, "trust") == 0.0);
  CHECK(near(number(e.deltas, "intimacy"), eros::core::BREAK_UP_CHEMISTRY - 0.9, 1e-3));
  CHECK(must(e.label_changes) == Value{{"chemistry", {{"from", "lover"}, {"to", "spark"}}}});
  const auto context =
      co_await scalar<Value>(pool, "SELECT context FROM engine.companion_affinity_events");
  CHECK(context == Value{{"from", "dating"}, {"to", "ex"}, {"cold_war", "ended"}});

  // Already below zero, chemistry stays where it is; its balance goes all the same.
  co_await put(pool, 0.5, 0.3, -0.3, -0.2, std::string(BUFFERED));
  co_await run_script(pool, "UPDATE engine.companion_affinity SET relationship_status = 'engaged'");
  const auto cold =
      co_await move_to(pool, standing(RelationshipStatus::Ex), Cause{Cause::Streak{}});
  CHECK(cold == affinity::RelationshipWrite{.wrote = true, .chem_fell = false});
  const auto stayed = co_await affinity::load(pool, D1());
  REQUIRE(stayed.has_value());
  CHECK(near(must(*stayed).intimacy, -0.3, 1e-3));
  CHECK(near(must(*stayed).tension, -0.2, 1e-3));
  const auto cleared =
      co_await scalar<Value>(pool, "SELECT pending_deltas FROM engine.companion_affinity");
  CHECK(number(cleared, "intimacy") == 0.0);
}

affinity::ActivityVerdict verdict(AxisGrades grades, double weight) {
  return affinity::ActivityVerdict{
      .activity_id = id("00000000-0000-0000-0000-0000000000a1"),
      .grades = grades,
      .levels = EndpointLevelReads(),
      .weight = weight,
      .turns = 6,
      .reason = "约会很愉快",
      .boost = 1.0,
      .growth_scale = 1.0,
      .generation_id = std::nullopt,
      .llm_attempts = std::nullopt,
      .gateway_errors = std::nullopt,
      .journal_tz = std::nullopt,
  };
}

asio::awaitable<std::optional<std::pair<Affinity, affinity::EventDeltas>>>
settle(Pool pool, affinity::ActivityVerdict v, AffinityTuning tuning) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*connection);
  REQUIRE(begun.has_value());
  auto settled = co_await affinity::persist_activity_in_tx(*connection, D1(), std::move(v), tuning);
  INFO((settled ? std::string() : to_string(settled.error())));
  REQUIRE(settled.has_value());
  const auto committed = co_await eros::store::commit(*connection);
  REQUIRE(committed.has_value());
  co_return std::move(*settled);
}

asio::awaitable<void> activities(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const auto no_row = co_await settle(pool, verdict(AxisGrades(), 1.0), AffinityTuning());
  CHECK(no_row == std::nullopt);
  co_await fresh(pool);

  // Within one tier: nothing is capped.
  co_await put(pool, 0.2, 0.2, 0.1, 0.1, "{}");
  const auto small = co_await settle(
      pool, verdict(AxisGrades{.trust = 1, .intrigue = 0, .intimacy = 1, .tension = 0}, 1.5),
      AffinityTuning());
  REQUIRE(small.has_value());
  const auto& [after, deltas] = must(small);
  CHECK(deltas.effective.trust > 0.0);
  CHECK(deltas.lines.bond > 0.0);
  const auto stored = co_await affinity::load(pool, D1());
  REQUIRE(stored.has_value());
  CHECK(*stored == std::optional(after));
  const auto context =
      co_await scalar<Value>(pool, "SELECT context FROM engine.companion_affinity_events");
  CHECK(context["activity_id"] == "00000000-0000-0000-0000-0000000000a1");
  CHECK(context["turns"] == 6);
  CHECK(context["weight"] == 1.5);
  CHECK(context["reason"] == "约会很愉快");
  CHECK(context["grades"]["trust"] == 1);
  CHECK_FALSE(context.contains("capped"));

  const auto read = co_await affinity::activity_event_deltas(
      pool, D1(), id("00000000-0000-0000-0000-0000000000a1"));
  REQUIRE(read.has_value());
  CHECK(near(must(*read).effective.trust, deltas.effective.trust, 1e-12));
  CHECK(near(must(*read).lines.bond, deltas.lines.bond, 1e-12));
  CHECK(must(*read).label_changes == deltas.label_changes);
  const auto other = co_await affinity::activity_event_deltas(
      pool, D1(), id("00000000-0000-0000-0000-0000000000a2"));
  REQUIRE(other.has_value());
  CHECK(*other == std::nullopt);
  const auto turn = co_await affinity::latest_turn_event(pool, D1());
  REQUIRE(turn.has_value());
  CHECK(*turn == std::nullopt);

  // Eight turns' worth from tier 2: bond stops one tier up, keeps nothing buffered, and the other
  // line keeps its balance.
  co_await run_script(pool, "DELETE FROM engine.companion_affinity_events");
  co_await put(pool, 0.25, 0.25, 0.2, 0.2,
               R"({"trust": 0, "intrigue": 0.02, "intimacy": 0.02, "tension": 0})");
  AffinityTuning gated;
  gated.delta_threshold = 0.05;
  const auto large = co_await settle(
      pool, verdict(AxisGrades{.trust = 4, .intrigue = 0, .intimacy = 0, .tension = 0}, 8.0),
      gated);
  REQUIRE(large.has_value());
  const Affinity& capped = must(large).first;
  CHECK(capped.bond_tier() == 3);
  CHECK(near(capped.bond_score(), eros::core::tier_raise_target(0.25), 1e-3));
  CHECK(must(must(large).second.label_changes).bond.has_value());
  CHECK_FALSE(must(must(large).second.label_changes).chemistry.has_value());
  const auto capped_context =
      co_await scalar<Value>(pool, "SELECT context FROM engine.companion_affinity_events");
  CHECK(capped_context["capped"] == Value::array({"bond"}));
  const auto pending =
      co_await scalar<Value>(pool, "SELECT pending_deltas FROM engine.companion_affinity");
  CHECK(number(pending, "trust") == 0.0);
  CHECK(number(pending, "intrigue") == 0.0);
  CHECK(number(pending, "intimacy") == 0.02);
  CHECK(capped_context["pending_after"] == pending);

  // Unreadable columns read as no deltas; unreadable labels as no tier moved.
  const std::optional<Value> effective(to_value(AffinityDeltas{}));
  const std::optional<Value> lines(Value{{"bond", 0.5}, {"chemistry", 0}});
  using affinity::EventDeltas;
  const auto unlabelled = EventDeltas::from_columns(effective, lines, Value("x"));
  CHECK(must(unlabelled).lines.bond == 0.5);
  CHECK(must(unlabelled).label_changes == std::nullopt);
  CHECK(EventDeltas::from_columns(effective, std::nullopt, std::nullopt) == std::nullopt);
  CHECK(EventDeltas::from_columns(effective, Value{{"bond", 0.5}}, std::nullopt) == std::nullopt);
}

// Rows of `...c1` with `...b1` in three sessions, two tied on the clock, and `...c2`'s own.
constexpr std::string_view ROWS = R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('00000000-0000-0000-0000-0000000000d3', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'text'),
  ('00000000-0000-0000-0000-0000000000d4', '00000000-0000-0000-0000-0000000000c2',
   '00000000-0000-0000-0000-0000000000b2', 'text');
INSERT INTO engine.companion_affinity (session_id, user_id, instance_id, updated_at) VALUES
  ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', '2026-12-01T00:00:00Z'),
  ('00000000-0000-0000-0000-0000000000d2', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', '2026-12-02T00:00:00Z'),
  ('00000000-0000-0000-0000-0000000000d3', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', '2026-12-01T00:00:00Z'),
  ('00000000-0000-0000-0000-0000000000d4', '00000000-0000-0000-0000-0000000000c2',
   '00000000-0000-0000-0000-0000000000b2', '2026-12-03T00:00:00Z');
)";

asio::awaitable<void> lists(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));
  const auto latest = co_await affinity::load_latest_for_pair(pool, C1(), B1());
  REQUIRE(latest.has_value());
  CHECK(must(*latest).session_id == id("00000000-0000-0000-0000-0000000000d2"));
  const auto no_pair = co_await affinity::load_latest_for_pair(
      pool, C1(), id("00000000-0000-0000-0000-0000000000b2"));
  REQUIRE(no_pair.has_value());
  CHECK(*no_pair == std::nullopt);

  // Newest first, the larger session id first on a tie; the next page starts after the last row.
  const auto page = co_await affinity::list_for_user(pool, C1(), std::nullopt, 2);
  REQUIRE(page.has_value());
  REQUIRE(page->size() == 2);
  CHECK(page->at(0).affinity == must(*latest));
  CHECK(page->at(0).genome_id == std::optional(id("00000000-0000-0000-0000-0000000000a1")));
  CHECK(page->at(1).affinity.session_id == id("00000000-0000-0000-0000-0000000000d3"));
  const std::pair<Timestamp, Uuid> cursor(page->at(1).affinity.updated_at,
                                          page->at(1).affinity.session_id);
  const auto rest = co_await affinity::list_for_user(pool, C1(), cursor, 2);
  REQUIRE(rest.has_value());
  REQUIRE(rest->size() == 1);
  CHECK(rest->front().affinity.session_id == D1());
}

asio::awaitable<void> lists_events(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(EVENTS));
  const auto all = co_await events_of(pool, std::nullopt);
  REQUIRE(all.size() == 7);
  CHECK(all.front().event_type == "relationship");
  CHECK(all.front().state_after == std::nullopt);
  CHECK(all.back().id == id("00000000-0000-0000-0000-000000000e05"));
  const auto page = co_await affinity::list_events(pool, D1(), 2, 1, std::nullopt);
  REQUIRE(page.has_value());
  REQUIRE(page->size() == 2);
  CHECK(page->at(0) == all.at(1));
  CHECK(page->at(1) == all.at(2));
  const auto gifts = co_await events_of(pool, "gift");
  REQUIRE(gifts.size() == 1);
  CHECK(gifts.front().created_at == at("2026-12-01T09:00:00Z"));
  // A relationship event is no turn.
  const auto turn = co_await affinity::latest_turn_event(pool, D1());
  REQUIRE(turn.has_value());
  CHECK(must(*turn).id == id("00000000-0000-0000-0000-000000000e06"));
}

// Sets the row's trust and intimacy in a transaction it opens on `connection` and leaves open.
asio::awaitable<void> write_in_flight(eros::store::Connection* connection, double trust,
                                      double intimacy) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto begun = co_await eros::store::begin(*connection);
  REQUIRE(begun.has_value());
  const auto written =
      co_await eros::store::query("UPDATE engine.companion_affinity SET trust = $1, intimacy = $2, "
                                  "updated_at = now()")
          .bind(trust)
          .bind(intimacy)
          .execute(*connection);
  REQUIRE(written.has_value());
}

// Two turns at once: the second waits for the first and adds to what it committed.
asio::awaitable<void> concurrent_turns(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const Affinity a = co_await fresh(pool);
  auto first = (co_await pool.acquire()).value();
  const double step = 2 * AffinityTuning().grade_unit_bond;
  co_await write_in_flight(&*first, step, 0.0);

  Turn graded;
  graded.grades.trust = 2;
  const auto second = start(executor, persist(pool, a, graded));
  co_await wait_for_lock_wait(pool);
  CHECK_FALSE(second->has_value());
  const auto committed = co_await eros::store::commit(*first);
  REQUIRE(committed.has_value());
  co_await finish(second);
  const auto stored = co_await affinity::load(pool, D1());
  REQUIRE(stored.has_value());
  CHECK(near(must(*stored).trust, a.trust + (2 * step), 1e-9));
}

// A drop while a turn is being written: it falls from the lines that turn committed.
asio::awaitable<void> concurrent_drop(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const Pool pool = co_await seeded_pool(std::move(url), "");
  co_await fresh(pool);
  co_await put(pool, 0.10, 0.10, 0.9, 0.7, "{}");
  auto turn = (co_await pool.acquire()).value();
  co_await write_in_flight(&*turn, 0.2, 0.5);

  const std::vector<AffinityLine> chemistry{AffinityLine::Chemistry};
  const auto dropping = start(executor, affinity::persist_life_choice_drop(
                                            pool, D1(), id("00000000-0000-0000-0000-0000000000e1"),
                                            "decline", chemistry, AffinityTuning()));
  co_await wait_for_lock_wait(pool);
  CHECK_FALSE(dropping->has_value());
  const auto committed = co_await eros::store::commit(*turn);
  REQUIRE(committed.has_value());
  const auto dropped = co_await finish(dropping);
  REQUIRE(dropped.has_value());
  const auto stored = co_await affinity::load(pool, D1());
  REQUIRE(stored.has_value());
  CHECK(near(must(*stored).trust, 0.2, 1e-6));
  const auto before =
      co_await scalar<Value>(pool, "SELECT state_before FROM engine.companion_affinity_events");
  CHECK(near(number(before, "intimacy"), 0.5, 1e-6));
}

} // namespace

TEST_CASE("repo_affinity::load_or_create_and_load", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, loads(database.url()));
}

TEST_CASE("repo_affinity::persist_with_event_writes_row_event_and_journal", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, graded(database.url()));
}

TEST_CASE("repo_affinity::judged_endpoints_status_reasons_and_clause", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, reads(database.url()));
}

TEST_CASE("repo_affinity::set_cold_war", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, cold_war(database.url()));
}

TEST_CASE("repo_affinity::record_ghost_counts_on_the_row", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, ghosts(database.url()));
}

TEST_CASE("repo_affinity::persist_life_choice_drop", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, choice_drops(database.url()));
}

TEST_CASE("repo_affinity::write_relationship_and_break_up", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, relationships(database.url()));
}

TEST_CASE("repo_affinity::persist_activity_caps_each_line_at_one_tier", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, activities(database.url()));
}

TEST_CASE("repo_affinity::load_latest_for_pair_and_list_for_user", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, lists(database.url()));
}

TEST_CASE("repo_affinity::list_events_and_latest_turn_event", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, lists_events(database.url()));
}

TEST_CASE("repo_affinity::concurrent_persist_with_event_does_not_lose_updates", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, concurrent_turns(database.url()));
}

TEST_CASE("repo_affinity::a_drop_waits_for_a_write_in_flight", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, concurrent_drop(database.url()));
}
