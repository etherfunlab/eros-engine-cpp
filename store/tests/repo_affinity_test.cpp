// SPDX-License-Identifier: MIT
#include "eros/store/repo/affinity.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/affinity_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/journal.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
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
using eros::core::Timestamp;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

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
