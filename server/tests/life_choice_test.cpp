// SPDX-License-Identifier: MIT
// Her choices: the rules, upstream's tables, what `maybe_ask` makes of a session's judged turns,
// and what it writes.
#include "app_state.hpp"
#include "log.hpp"
#include "pipeline/life_choice.hpp"
#include "pipeline/proactive_cue.hpp"
#include "support/app_test.hpp"
#include "support/fake_provider.hpp"
#include "support/filter_turn.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/side_call.hpp"
#include "support/test_database.hpp"

#include "eros/core/events.hpp"
#include "eros/core/json.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/life_choices.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace core = eros::core;
namespace life_choice = eros::server::pipeline::life_choice;
namespace proactive = eros::server::pipeline::proactive;
using core::RelationshipStatus;
using core::Uuid;
using eros::server::AppState;
using eros::server::testing::answers;
using eros::server::testing::fails;
using eros::server::testing::kOneModel;
using eros::server::testing::on_own_strand;
using eros::server::testing::provider_state;
using eros::server::testing::run_until_done;
using eros::server::testing::script;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;
using life_choice::JudgedEndpoints;
using life_choice::LifeChoiceKind;
using Turns = std::vector<JudgedEndpoints>;
using Kinds = std::vector<std::string>;

constexpr std::string_view kSession = "00000000-0000-0000-0000-0000000000d1";
constexpr std::string_view kInstance = "00000000-0000-0000-0000-0000000000b1";
constexpr std::string_view kArrest = "00000000-0000-0000-0000-000000000003";
constexpr std::string_view kNoArrest = "00000000-0000-0000-0000-000000000004";

// `n` turns of these values.
Turns turns(std::size_t n, double warmth, double patience, std::int16_t grade = 2) {
  return Turns(n, {.warmth = warmth, .patience = patience, .patience_grade = grade});
}

Turns hot(std::size_t n) { return turns(n, 0.8, 0.8); }

// Judged turns with these warmths, newest first.
Turns warmths(const std::vector<double>& values) {
  Turns out;
  for (const double warmth : values) {
    out.push_back({.warmth = warmth, .patience = 0.8, .patience_grade = 2});
  }
  return out;
}

// The `Etc/GMT` zone in which it is now `hour` o'clock; `Etc/GMT-8` is UTC+8.
std::string zone_at(int hour) {
  const int utc = static_cast<int>((core::utc_now().timestamp_micros() / 3'600'000'000) % 24);
  int offset = hour - utc;
  if (offset < -12) {
    offset += 24;
  } else if (offset > 12) {
    offset -= 24;
  }
  return std::format("Etc/GMT{:+}", -offset);
}

// What a session looks like when a judged turn has just been written. Nothing in the default one
// calls for an ask.
struct Scene {
  // GCC wants a default on every member a designated initialiser may leave out.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::string status = "none";
  bool cold_war = false;
  double bond = 0.0;
  double chem = 0.0;
  Turns judged = {};
  // The affinity scope her newest reply recorded.
  bool chemistry_scope = true;
  // Her `art_metadata`, beside the time zone.
  std::string art = {};
  // The hour on her clock.
  int hour = 3;
  std::string sql = {};
  // `[tasks.*]` blocks beside the chat's.
  std::string config = {};
  // NOLINTEND(readability-redundant-member-init)
};

// Every kind she asks for.
constexpr std::array kAsks{
    LifeChoiceKind::SleepTogether,  LifeChoiceKind::FallAsleepTogether,
    LifeChoiceKind::Propose,        LifeChoiceKind::Confess,
    LifeChoiceKind::PartnerUp,      LifeChoiceKind::BreakUp,
    LifeChoiceKind::TravelTogether, LifeChoiceKind::BatheTogether,
    LifeChoiceKind::EatTogether,    LifeChoiceKind::FormalDinner,
    LifeChoiceKind::BailOut,
};

// What the request for her message was made for, by its last message: the kind she asks for, or
// `cold_war`.
std::string kind_asked(const core::Value& request) {
  const auto cue = request["body"]["messages"].back()["content"].get<std::string>();
  for (const LifeChoiceKind kind : kAsks) {
    const proactive::LifeChoiceCue ask =
        proactive::LifeChoiceCue::Ask{.kind = kind, .anchor_seen = std::nullopt};
    if (cue == ask.text()) {
      return std::string(eros::store::repo::life_choices::as_str(kind));
    }
  }
  const proactive::Occasion cold_war = proactive::Occasion::ColdWar{};
  CHECK(cue == cold_war.cue(0, core::PersonaTraits(), std::nullopt));
  return "cold_war";
}

// A migrated database whose one session is set to a scene at a time, the model she speaks through,
// and the log. By default she says nothing when asked to, so that no ask is written and each one
// that is due shows.
class Stage {
public:
  explicit Stage(const core::Value& model = answers("fake/primary", " "))
      : provider_(script({model})) {
    eros::server::log::init([](std::string_view) { return std::optional<std::string>{}; }, logged_,
                            errors_);
  }

  void set(const Scene& scene) {
    std::string sql = std::format(
        "DELETE FROM engine.companion_affinity_events; DELETE FROM engine.companion_affinity; "
        "DELETE FROM engine.llm_generations; DELETE FROM engine.life_choices; DELETE FROM "
        "engine.persona_events; DELETE FROM engine.chat_messages;"
        "UPDATE engine.persona_genomes SET art_metadata = '{{\"timezone\": \"{}\"{}{}}}';"
        "INSERT INTO engine.companion_affinity (id, session_id, user_id, instance_id, trust, "
        "intrigue, intimacy, tension, warmth_grade, patience_grade, relationship_status, "
        "cold_war_since) VALUES ('00000000-0000-0000-0000-0000000000aa', '{}', "
        "'00000000-0000-0000-0000-0000000000c1', '{}', {}, {}, {}, {}, 3, 3, '{}', {});"
        "INSERT INTO engine.chat_messages (session_id, role, content, metadata) VALUES ('{}', "
        "'assistant', 'mm', '{{\"memory_scope\": \"full\", \"affinity_scope\": {{\"trust\": {}, "
        "\"warmth\": false, \"tension\": false, \"intimacy\": false, \"intrigue\": false, "
        "\"patience\": false}}}}');",
        zone_at(scene.hour), scene.art.empty() ? "" : ", ", scene.art, kSession, kInstance,
        scene.bond, scene.bond, scene.chem, scene.chem, scene.status,
        scene.cold_war ? "now()" : "NULL", kSession, scene.chemistry_scope);
    for (std::size_t i = 0; i < scene.judged.size(); ++i) {
      const JudgedEndpoints& turn = scene.judged[i];
      sql += std::format(
          "INSERT INTO engine.llm_generations (generation_id, task) VALUES ('g{0}', "
          "'affinity_evaluation'); INSERT INTO engine.companion_affinity_events (affinity_id, "
          "event_type, generation_id, state_after, created_at) VALUES "
          "('00000000-0000-0000-0000-0000000000aa', 'message', 'g{0}', '{{\"warmth\": {1}, "
          "\"patience\": {2}, \"patience_grade\": {3}}}', now() - interval '{0} seconds');",
          i + 1, turn.warmth, turn.patience, turn.patience_grade);
    }
    run_until_done(io_, run_script(pool_, sql + scene.sql));
  }

  // The kinds she would ask for in the scene, in order; not one of them leaves a row.
  Kinds asks(const Scene& scene) {
    set(scene);
    return again(scene.config);
  }

  Kinds again(const std::string& config = "") {
    const std::string before = rows();
    const std::size_t requests = provider_.requests().size();
    ask(config);
    CHECK(rows() == before);
    CHECK_FALSE(logged_.str().contains("failed"));
    Kinds kinds;
    const auto all = provider_.requests();
    for (std::size_t i = requests; i < all.size(); ++i) {
      kinds.push_back(kind_asked(all[i]));
    }
    return kinds;
  }

  // One `maybe_ask`, whose lines are then the log's only ones.
  void ask(const std::string& config = "") {
    AppState state = provider_state(pool_, provider_, std::string(kOneModel) + config);
    const auto persona =
        run_until_done(io_, eros::store::repo::persona::load_companion(pool_, id(kInstance)));
    logged_.str("");
    run_until_done(io_,
                   on_own_strand(life_choice::maybe_ask(std::move(state), id(kSession),
                                                        id("00000000-0000-0000-0000-0000000000c1"),
                                                        id(kInstance), must(persona.value()))));
  }

  bool asks_for(std::string_view kind, const Scene& scene) {
    return std::ranges::contains(asks(scene), kind);
  }

  double growth_scale() {
    return run_until_done(io_, life_choice::growth_scale_for(pool_, id(kSession)));
  }

  std::string text(std::string sql) {
    return run_until_done(io_, scalar<std::string>(pool_, std::move(sql)));
  }
  void run(std::string sql) { run_until_done(io_, run_script(pool_, std::move(sql))); }

  // The session's `cold_war` entries and whether one is on.
  std::string cold_war() {
    return text("SELECT concat_ws('|', (SELECT string_agg(context->>'cold_war', ',' ORDER BY "
                "created_at) FROM engine.companion_affinity_events WHERE event_type = "
                "'relationship'), (SELECT cold_war_since IS NOT NULL FROM "
                "engine.companion_affinity))");
  }

  [[nodiscard]] std::string log() const { return logged_.str(); }
  [[nodiscard]] std::size_t requests() const { return provider_.requests().size(); }

private:
  std::string rows() {
    return text("SELECT concat_ws('|', (SELECT count(*) FROM engine.life_choices), (SELECT "
                "count(*) FROM engine.chat_messages))");
  }

  std::ostringstream logged_;
  std::ostringstream errors_;
  TestDatabase database_;
  eros::llm::testing::FakeProvider provider_;
  asio::io_context io_;
  eros::store::Pool pool_ = run_until_done(io_, seeded_pool(database_.url(), ""));
};

// A choice of `kind` that ended in `status`, asked `days` ago and answered a minute later.
std::string answered(std::string_view kind, std::string_view status, int days) {
  return std::format("INSERT INTO engine.life_choices (session_id, kind, status, asked_at, "
                     "resolved_at) VALUES ('{}', '{}', '{}', now() - interval '{} days', now() - "
                     "interval '{} days' + interval '1 minute');",
                     kSession, kind, status, days, days);
}

// A choice waiting for its answer since before the scene's judged turns.
std::string pending() {
  return std::format("INSERT INTO engine.life_choices (session_id, kind, status, asked_at) VALUES "
                     "('{}', 'travel_together', 'pending', now() - interval '1 hour');",
                     kSession);
}

// An event of hers under way.
std::string event(std::string_view kind) {
  return std::format("INSERT INTO engine.persona_events (instance_id, event_key, kind, started_at, "
                     "ends_at) VALUES ('{}', '{}', '{}', now() - interval '5 minutes', now() + "
                     "interval '1 hour');",
                     kInstance, kind, kind);
}

// A police event of hers, half an hour long.
std::string police(std::string_view event_id, int minutes_ago) {
  return std::format("INSERT INTO engine.persona_events (id, instance_id, event_key, kind, "
                     "started_at, ends_at) VALUES ('{}', '{}', 'police', 'police_encounter', now() "
                     "- interval '{} minutes', now() + interval '30 minutes' - interval '{} "
                     "minutes');",
                     event_id, kInstance, minutes_ago, minutes_ago);
}

// `scene` with one thing changed.
template <class Change> Scene but(Scene scene, Change change) {
  change(scene);
  return scene;
}

} // namespace

TEST_CASE("life_choice::romantic_kind_table") {
  using K = LifeChoiceKind;
  const auto kind = [](std::uint8_t chem, std::uint8_t bond, RelationshipStatus status,
                       const Turns& judged, bool slept, bool fell_asleep, bool cooling,
                       std::optional<bool> avoidant = std::nullopt) {
    return life_choice::romantic_kind(chem, bond, status, judged, slept, fell_asleep, cooling,
                                      avoidant);
  };
  constexpr auto DATING = RelationshipStatus::Dating;
  constexpr auto PARTNER = RelationshipStatus::Partner;
  Turns mixed = hot(8);
  mixed[1].patience = 0.5;
  mixed[4].warmth = 0.1;
  mixed[7].warmth = 0.1;
  CHECK(kind(3, 3, DATING, hot(3), false, false, false) == K::SleepTogether);
  CHECK(kind(3, 3, DATING, hot(2), false, false, false) == std::nullopt);
  CHECK(kind(2, 5, DATING, hot(3), false, false, false) == std::nullopt);
  CHECK(kind(4, 4, DATING, hot(8), false, false, false) == K::Propose);
  CHECK(kind(4, 4, DATING, hot(8), false, false, true) == K::SleepTogether);
  CHECK(kind(4, 4, DATING, mixed, true, false, false) == K::Propose);
  Turns four = mixed;
  four[0].patience = 0.69;
  CHECK(kind(4, 4, DATING, four, true, false, false) == std::nullopt);
  CHECK(kind(4, 3, DATING, hot(8), true, false, false) == std::nullopt);
  CHECK(kind(5, 5, DATING, hot(8), true, false, true) == std::nullopt);

  // Only a couple is proposed to.
  for (const RelationshipStatus status : core::RelationshipStatus_ALL) {
    const bool proposes = status == DATING || status == RelationshipStatus::Fwb ||
                          status == RelationshipStatus::Situationship;
    CHECK(kind(5, 5, status, hot(8), true, true, false) ==
          (proposes ? std::optional{K::Propose} : std::nullopt));
  }
  // A bare partnership asks to fall asleep at chemistry 3, for sex at 4.
  CHECK(kind(3, 3, PARTNER, hot(3), false, false, false) == K::FallAsleepTogether);
  CHECK(kind(4, 4, PARTNER, hot(8), false, false, false) == K::SleepTogether);
  CHECK(kind(4, 4, RelationshipStatus::None, hot(8), false, false, false) == K::FallAsleepTogether);
  // Each sleep ask is settled on its own.
  CHECK(kind(3, 3, PARTNER, hot(3), false, true, false) == std::nullopt);
  CHECK(kind(3, 3, DATING, hot(3), false, true, false) == K::SleepTogether);
  CHECK(kind(4, 4, PARTNER, hot(8), true, false, false) == std::nullopt);

  // Her attachment moves the proposal and not the sleep ask. The cold turns are the newest.
  const auto window = [](std::size_t hits) {
    Turns out = hot(8);
    std::fill_n(out.begin(), 8 - hits, turns(1, 0.1, 0.1).front());
    return out;
  };
  const std::vector<std::pair<std::optional<bool>, std::size_t>> attachments{
      {true, 7},
      {std::nullopt, 5},
      {false, 3},
  };
  for (const auto& [avoidant, hits] : attachments) {
    CHECK(kind(4, 4, DATING, window(hits), true, true, false, avoidant) == K::Propose);
    CHECK(kind(4, 4, DATING, window(hits - 1), true, true, false, avoidant) == std::nullopt);
    CHECK(kind(3, 3, DATING, hot(3), false, false, false, avoidant) == K::SleepTogether);
    CHECK(kind(3, 3, DATING, hot(2), false, false, false, avoidant) == std::nullopt);
  }
}

TEST_CASE("life_choice::qualifies_tables") {
  const auto cool = [](double warmth) { return turns(1, warmth, 0.1).front(); };
  const Turns three{cool(0.5), cool(0.2), cool(0.6), cool(0.1), cool(0.9)};
  const Turns two{cool(0.5), cool(0.49), cool(0.6), cool(0.1)};
  CHECK(life_choice::bathe_qualifies(2, true, three));
  CHECK_FALSE(life_choice::bathe_qualifies(1, true, three));
  CHECK_FALSE(life_choice::bathe_qualifies(2, std::nullopt, three));
  CHECK(life_choice::bathe_qualifies(3, std::nullopt, three));
  CHECK_FALSE(life_choice::bathe_qualifies(5, false, three));
  CHECK_FALSE(life_choice::bathe_qualifies(5, true, two));

  Turns lukewarm = hot(3);
  lukewarm[2].patience = 0.7;
  CHECK(life_choice::travel_qualifies(3, hot(3)));
  CHECK(life_choice::travel_qualifies(5, hot(3)));
  CHECK_FALSE(life_choice::travel_qualifies(2, hot(3)));
  CHECK_FALSE(life_choice::travel_qualifies(3, hot(2)));
  CHECK_FALSE(life_choice::travel_qualifies(3, lukewarm));

  CHECK(life_choice::formal_dinner_qualifies(3, hot(3)));
  CHECK(life_choice::formal_dinner_qualifies(5, hot(3)));
  CHECK_FALSE(life_choice::formal_dinner_qualifies(2, hot(3)));
  CHECK_FALSE(life_choice::formal_dinner_qualifies(3, hot(2)));
  CHECK_FALSE(life_choice::formal_dinner_qualifies(3, lukewarm));

  CHECK(life_choice::eat_together_qualifies(2, warmths({0.45, 0.45, 0.45})));
  CHECK(life_choice::eat_together_qualifies(5, warmths({0.45, 0.45, 0.45})));
  CHECK_FALSE(life_choice::eat_together_qualifies(2, warmths({0.45, 0.45})));
  CHECK_FALSE(life_choice::eat_together_qualifies(2, warmths({0.44, 0.44, 0.44})));
  CHECK_FALSE(life_choice::eat_together_qualifies(1, warmths({0.5, 0.5, 0.5})));
  CHECK(life_choice::eat_together_qualifies(2, warmths({0.5, 0.1, 0.5, 0.1, 0.5})));
}

TEST_CASE("life_choice::meal_hours_and_her_clock") {
  for (int hour = 0; hour < 24; ++hour) {
    const bool lunch = hour >= 11 && hour < 14;
    const bool dinner = hour >= 17 && hour < 21;
    CHECK(life_choice::meal_hours_open(LifeChoiceKind::EatTogether, hour) == (lunch || dinner));
    CHECK(life_choice::meal_hours_open(LifeChoiceKind::FormalDinner, hour) == dinner);
    CHECK_FALSE(life_choice::meal_hours_open(LifeChoiceKind::TravelTogether, hour));
  }
  // Her zone, then the user's, then Singapore's.
  const auto now = at("2026-12-08T17:30:00Z");
  CHECK(life_choice::local_hour("America/New_York", std::nullopt, now) == 12);
  CHECK(life_choice::local_hour(std::nullopt, "America/New_York", now) == 12);
  CHECK(life_choice::local_hour("Europe/London", "America/New_York", now) == 17);
  CHECK(life_choice::local_hour("Mars/Base", std::nullopt, now) == 1);
  CHECK(life_choice::local_hour(std::nullopt, std::nullopt, now) == 1);
  CHECK(life_choice::local_hour(std::nullopt, "Mars/Base", now) == 1);
}

TEST_CASE("life_choice::one_police_event_in_three_ends_in_an_arrest") {
  CHECK(life_choice::arrested(id(kArrest)));
  CHECK_FALSE(life_choice::arrested(id(kNoArrest)));
  int hits = 0;
  for (int i = 0; i < 300; ++i) {
    hits += life_choice::arrested(id(std::format("00000000-0000-0000-0000-{:012x}", i))) ? 1 : 0;
  }
  CHECK(hits == 100);
}

TEST_CASE("life_choice::maybe_ask_writes_nothing_on_default_affinity", "[db]") {
  Stage stage;
  CHECK(stage.asks({}).empty());
  CHECK(stage.asks({.judged = turns(1, 0.5, 0.5)}).empty());
  CHECK(stage.log().empty());
  CHECK(stage.cold_war() == "f");
  // Without an affinity row there is nothing to read.
  stage.run("DELETE FROM engine.companion_affinity");
  CHECK(stage.again().empty());
  CHECK(stage.log().empty());
}

TEST_CASE("life_choice::growth_is_halved_in_a_cold_war", "[db]") {
  Stage stage;
  stage.set({});
  CHECK(stage.growth_scale() == 1.0);
  stage.set({.cold_war = true});
  CHECK(stage.growth_scale() == 0.5);
  stage.run("DELETE FROM engine.companion_affinity");
  CHECK(stage.growth_scale() == 1.0);
}

TEST_CASE("life_choice::cold_war_threshold_cases", "[db]") {
  Stage stage;
  const Turns lowest = turns(3, 0.5, 0.1, 1);
  CHECK(stage.asks({.judged = turns(2, 0.5, 0.1, 1)}).empty());
  CHECK(stage.cold_war() == "f");

  // The flag is written though nothing is said, and she does not try again.
  CHECK(stage.asks({.judged = lowest}) == Kinds{"cold_war"});
  CHECK(stage.cold_war() == "entered|t");
  CHECK(stage.log().contains("INFO eros_engine_cpp: a cold war started session_id="));
  CHECK(stage.log().contains("WARN eros_engine_cpp: the cold war started with nothing said"));
  CHECK(stage.again().empty());
  CHECK(stage.cold_war() == "entered|t");

  // Neither her attachment nor a pending choice holds one back.
  CHECK(stage.asks({.judged = lowest, .art = R"("avoidant": true)", .sql = pending()}) ==
        Kinds{"cold_war"});

  // It ends in silence, after as many turns above the lowest as her attachment takes.
  CHECK(stage.asks({.cold_war = true, .judged = turns(2, 0.5, 0.5)}).empty());
  CHECK(stage.cold_war() == "t");
  CHECK(stage.asks({.cold_war = true, .judged = turns(3, 0.5, 0.5)}).empty());
  CHECK(stage.cold_war() == "ended|f");
  CHECK(stage.log().contains("INFO eros_engine_cpp: the cold war ended session_id="));
  CHECK(stage.asks({.cold_war = true, .judged = turns(3, 0.5, 0.5), .art = R"("avoidant": true)"})
            .empty());
  CHECK(stage.cold_war() == "t");
  stage.asks({.cold_war = true, .judged = turns(2, 0.5, 0.5), .art = R"("avoidant": false)"});
  CHECK(stage.cold_war() == "ended|f");

  // A voice session takes no part.
  stage.asks({
      .judged = lowest,
      .sql = "UPDATE engine.chat_sessions SET channel = 'voice' WHERE channel = 'text';",
  });
  CHECK(stage.cold_war() == "f");
  stage.run("UPDATE engine.chat_sessions SET channel = 'text' WHERE id = '" +
            std::string(kSession) + "'");
}

TEST_CASE("life_choice::try_bail_threshold_cases", "[db]") {
  Stage stage;
  const Scene thief{.art = R"("loves_stealing": true)", .sql = police(kArrest, 40)};
  CHECK(stage.asks(thief) == Kinds{"bail_out"});
  // It reads nothing of the relationship.
  CHECK(stage.asks(but(thief, [](Scene& s) { s.cold_war = true; })) == Kinds{"bail_out"});

  CHECK(stage.asks(but(thief, [](Scene& s) { s.art = ""; })).empty());
  CHECK(stage.asks(but(thief, [](Scene& s) { s.sql = police(kNoArrest, 40); })).empty());
  CHECK(stage.asks(but(thief, [](Scene& s) { s.sql = police(kArrest, 61); })).empty());
  CHECK(stage.asks(but(thief, [](Scene& s) { s.sql = police(kArrest, -5); })).empty());
  CHECK(stage.asks(but(thief, [](Scene& s) { s.sql += pending(); })).empty());
  CHECK(stage.asks(but(thief, [](Scene& s) { s.sql += event("walking_together"); })).empty());
  CHECK(stage.asks(but(thief, [](Scene& s) { s.sql += event("traveling_together"); })).empty());
  CHECK(stage
            .asks(but(thief,
                      [](Scene& s) {
                        s.sql += std::format(
                            "INSERT INTO engine.life_choices (session_id, kind, status, asked_at, "
                            "resolved_at) VALUES ('{}', 'bail_out', 'declined', now() - interval "
                            "'10 minutes', now());",
                            kSession);
                      }))
            .empty());
  CHECK(stage
            .asks(but(thief,
                      [](Scene& s) {
                        s.config = "[tasks.pde_decision]\nmodel = \"m\"\nghosting = false\n";
                      }))
            .empty());
}

TEST_CASE("life_choice::try_break_up_threshold_cases", "[db]") {
  Stage stage;
  const Scene over{.status = "dating", .cold_war = true, .judged = turns(3, 0.5, 0.1, 1)};
  CHECK(stage.asks(over) == Kinds{"break_up"});
  for (const char* status : {"none", "peer", "ex"}) {
    CHECK(stage.asks(but(over, [&](Scene& s) { s.status = status; })).empty());
  }
  CHECK(stage.asks(but(over, [](Scene& s) { s.judged[1].patience_grade = 2; })).empty());
  CHECK(stage.asks(but(over, [](Scene& s) { s.judged.pop_back(); })).empty());
  CHECK(stage.asks(but(over, [](Scene& s) { s.sql = pending(); })).empty());
  CHECK(stage.asks(but(over, [](Scene& s) { s.sql = event("taking_space"); })).empty());
  // The turn that starts the cold war moves the anchor, and the break-up waits for new turns.
  CHECK(stage.asks(but(over, [](Scene& s) { s.cold_war = false; })) == Kinds{"cold_war"});
}

TEST_CASE("life_choice::try_confess_threshold_cases", "[db]") {
  Stage stage;
  // Warm and short of patience, so that no kind that wants both goes with it.
  const Scene fond{.chem = 0.5, .judged = turns(3, 0.8, 0.1)};
  const auto confesses = [&](const Scene& scene) { return stage.asks_for("confess", scene); };
  CHECK(confesses(fond));
  CHECK(confesses(but(fond, [](Scene& s) { s.status = "partner"; })));
  CHECK_FALSE(confesses(but(fond, [](Scene& s) { s.status = "dating"; })));
  CHECK_FALSE(confesses(but(fond, [](Scene& s) {
    s.cold_war = true;
    s.judged = turns(3, 0.8, 0.1, 1);
  })));
  CHECK_FALSE(confesses(but(fond, [](Scene& s) { s.chem = 0.34; })));
  CHECK_FALSE(confesses(but(fond, [](Scene& s) { s.bond = 0.7; })));
  CHECK_FALSE(confesses(but(fond, [](Scene& s) { s.chemistry_scope = false; })));
  CHECK_FALSE(confesses(but(fond, [](Scene& s) { s.judged[2].warmth = 0.7; })));
  CHECK_FALSE(confesses(but(fond, [](Scene& s) { s.judged.pop_back(); })));
  CHECK_FALSE(confesses(but(fond, [](Scene& s) { s.sql = answered("confess", "declined", 13); })));
  CHECK(confesses(but(fond, [](Scene& s) { s.sql = answered("confess", "declined", 15); })));
  CHECK_FALSE(confesses(but(fond, [](Scene& s) { s.sql = pending(); })));
  const auto changed = [](int days) {
    return std::format(
        "INSERT INTO engine.companion_affinity_events (affinity_id, event_type, context, "
        "created_at) VALUES ('00000000-0000-0000-0000-0000000000aa', 'relationship', '{{\"from\": "
        "\"dating\", \"to\": \"none\"}}', now() - interval '{} days');",
        days);
  };
  CHECK_FALSE(confesses(but(fond, [&](Scene& s) { s.sql = changed(13); })));
  CHECK(confesses(but(fond, [&](Scene& s) { s.sql = changed(15); })));
  // Her attachment moves how many turns it takes.
  CHECK(confesses(but(fond, [](Scene& s) {
    s.art = R"("avoidant": false)";
    s.judged.pop_back();
  })));
  CHECK_FALSE(confesses(but(fond, [](Scene& s) { s.art = R"("avoidant": true)"; })));
}

TEST_CASE("life_choice::try_partner_up_threshold_cases", "[db]") {
  Stage stage;
  // Patient and not warm.
  const Scene close{.bond = 0.5, .judged = turns(3, 0.1, 0.8), .chemistry_scope = false};
  CHECK(stage.asks(close) == Kinds{"partner_up"});
  CHECK(stage.asks(but(close, [](Scene& s) { s.status = "partner"; })).empty());
  CHECK(stage.asks(but(close, [](Scene& s) { s.bond = 0.34; })).empty());
  CHECK(stage.asks(but(close, [](Scene& s) { s.chem = 0.7; })).empty());
  CHECK(stage.asks(but(close, [](Scene& s) { s.judged[0].patience = 0.7; })).empty());
  CHECK(stage.asks(but(close, [](Scene& s) { s.sql = answered("partner_up", "ignored", 13); }))
            .empty());
  CHECK(stage.asks(but(close, [](Scene& s) { s.sql = pending(); })).empty());
}

TEST_CASE("life_choice::try_romance_threshold_cases", "[db]") {
  Stage stage;
  const Scene couple{.status = "dating", .bond = 0.5, .chem = 0.5, .judged = hot(3)};
  const auto sleeps = [&](const Scene& scene) { return stage.asks_for("sleep_together", scene); };
  CHECK(sleeps(couple));
  CHECK(stage.asks_for("fall_asleep_together", but(couple, [](Scene& s) { s.status = "none"; })));
  CHECK_FALSE(sleeps(but(couple, [](Scene& s) { s.chem = 0.34; })));
  CHECK_FALSE(sleeps(but(couple, [](Scene& s) { s.chemistry_scope = false; })));
  CHECK_FALSE(sleeps(but(couple, [](Scene& s) { s.judged[2].patience = 0.7; })));
  CHECK_FALSE(
      sleeps(but(couple, [](Scene& s) { s.sql = answered("sleep_together", "accepted", 400); })));
  CHECK(sleeps(but(couple, [](Scene& s) { s.sql = answered("sleep_together", "declined", 1); })));
  CHECK_FALSE(sleeps(but(couple, [](Scene& s) { s.sql = event("showering_together"); })));
  CHECK_FALSE(sleeps(but(couple, [](Scene& s) { s.sql = pending(); })));
  CHECK_FALSE(sleeps(but(couple, [](Scene& s) {
    s.cold_war = true;
    s.judged = turns(3, 0.8, 0.8, 1);
  })));

  const Scene devoted{.status = "dating", .bond = 0.7, .chem = 0.7, .judged = hot(5)};
  const auto proposes = [&](const Scene& scene) { return stage.asks_for("propose", scene); };
  CHECK(proposes(devoted));
  CHECK_FALSE(proposes(but(devoted, [](Scene& s) { s.judged.pop_back(); })));
  CHECK_FALSE(proposes(but(devoted, [](Scene& s) { s.bond = 0.6; })));
  CHECK_FALSE(proposes(but(devoted, [](Scene& s) { s.sql = answered("propose", "ignored", 13); })));
  CHECK(proposes(but(devoted, [](Scene& s) { s.sql = answered("propose", "ignored", 15); })));
  // What holds the ask for sex back does not hold a proposal.
  CHECK(proposes(but(devoted, [](Scene& s) { s.sql = event("showering_together"); })));
}

TEST_CASE("life_choice::try_bathe_threshold_cases", "[db]") {
  Stage stage;
  const Scene clean{.chem = 0.2, .judged = turns(3, 0.5, 0.1), .art = R"("hygienic": true)"};
  CHECK(stage.asks(clean) == Kinds{"bathe_together"});
  CHECK(stage.asks(but(clean, [](Scene& s) { s.art = ""; })).empty());
  CHECK(stage.asks(but(clean, [](Scene& s) { s.art = R"("hygienic": false)"; })).empty());
  CHECK(stage.asks(but(clean, [](Scene& s) { s.judged[1].warmth = 0.49; })).empty());
  CHECK(stage.asks(but(clean, [](Scene& s) { s.chemistry_scope = false; })).empty());
  CHECK(stage.asks(but(clean, [](Scene& s) { s.sql = answered("bathe_together", "accepted", 6); }))
            .empty());
  CHECK(stage.asks(but(clean, [](Scene& s) {
    s.sql = answered("bathe_together", "accepted", 8);
  })) == Kinds{"bathe_together"});
  CHECK(stage.asks(but(clean, [](Scene& s) { s.sql = event("sauna_together"); })).empty());
  CHECK(stage.asks(but(clean, [](Scene& s) { s.sql = pending(); })).empty());
}

TEST_CASE("life_choice::try_travel_threshold_cases", "[db]") {
  Stage stage;
  // The pair's scopes are not read.
  const Scene away{.status = "partner", .bond = 0.5, .judged = hot(3), .chemistry_scope = false};
  CHECK(stage.asks(away) == Kinds{"travel_together"});
  CHECK(stage.asks(but(away, [](Scene& s) { s.bond = 0.34; })).empty());
  CHECK(stage.asks(but(away, [](Scene& s) { s.judged.pop_back(); })).empty());
  CHECK(stage.asks(but(away, [](Scene& s) { s.sql = event("traveling_together"); })).empty());
  CHECK(stage.asks(but(away, [](Scene& s) { s.sql = answered("travel_together", "accepted", 13); }))
            .empty());
  CHECK(stage.asks(but(away, [](Scene& s) {
    s.sql = answered("travel_together", "accepted", 15);
  })) == Kinds{"travel_together"});
  // In a cold war the partner's lowest turns call for the break-up alone.
  CHECK(stage.asks(but(away, [](Scene& s) {
    s.cold_war = true;
    s.judged = turns(3, 0.8, 0.8, 1);
  })) == Kinds{"break_up"});
}

TEST_CASE("life_choice::try_meal_threshold_cases", "[db]") {
  Stage stage;
  const Scene hungry{
      .bond = 0.2,
      .judged = turns(3, 0.45, 0.1),
      .chemistry_scope = false,
      .hour = 12,
  };
  CHECK(stage.asks(hungry) == Kinds{"eat_together"});
  CHECK(stage.asks(but(hungry, [](Scene& s) { s.hour = 18; })) == Kinds{"eat_together"});
  CHECK(stage.asks(but(hungry, [](Scene& s) { s.hour = 15; })).empty());
  CHECK(stage.asks(but(hungry, [](Scene& s) { s.bond = 0.1; })).empty());
  CHECK(stage.asks(but(hungry, [](Scene& s) { s.judged[0].warmth = 0.44; })).empty());
  CHECK(stage.asks(but(hungry, [](Scene& s) { s.sql = answered("eat_together", "declined", 2); }))
            .empty());
  CHECK(stage.asks(but(hungry, [](Scene& s) {
    s.sql = answered("eat_together", "declined", 4);
  })) == Kinds{"eat_together"});
  CHECK(stage.asks(but(hungry, [](Scene& s) { s.sql = event("walking_together"); })).empty());
  CHECK(stage.asks(but(hungry, [](Scene& s) { s.sql = event("traveling_together"); })) ==
        Kinds{"eat_together"});

  const Scene dressed{.status = "dating", .chem = 0.5, .judged = hot(3), .hour = 18};
  const auto dines = [&](const Scene& scene) { return stage.asks_for("formal_dinner", scene); };
  CHECK(dines(dressed));
  CHECK_FALSE(dines(but(dressed, [](Scene& s) { s.hour = 12; })));
  CHECK_FALSE(dines(but(dressed, [](Scene& s) { s.chem = 0.34; })));
  CHECK_FALSE(dines(but(dressed, [](Scene& s) { s.chemistry_scope = false; })));
  CHECK_FALSE(dines(but(dressed, [](Scene& s) { s.judged[0].warmth = 0.7; })));
  CHECK_FALSE(
      dines(but(dressed, [](Scene& s) { s.sql = answered("formal_dinner", "declined", 13); })));
}

// The dinner before the trip, the everyday meal last: with nothing written, every ask that is due
// shows, in upstream's order.
TEST_CASE("life_choice::the_order_of_the_asks", "[db]") {
  Stage stage;
  const Scene all{
      .status = "dating",
      .bond = 0.5,
      .chem = 0.5,
      .judged = hot(5),
      .art = R"("loves_stealing": true)",
      .hour = 18,
      .sql = police(kArrest, 40),
  };
  CHECK(stage.asks(all) == Kinds{"bail_out", "sleep_together", "bathe_together", "formal_dinner",
                                 "travel_together", "eat_together"});
}

// The two checks for a meal share their line, which says whose it is.
TEST_CASE("life_choice::a_failed_check_is_logged", "[db]") {
  Stage stage;
  stage.set({.status = "dating", .chem = 0.5, .judged = hot(3), .hour = 18});
  stage.run("ALTER TABLE engine.life_choices RENAME TO gone");
  stage.ask();
  const std::string log = stage.log();
  for (const char* line : {
           R"(WARN eros_engine_cpp: travel choice failed: .* session_id=\S+\n)",
           R"(WARN eros_engine_cpp: meal choice failed: .* session_id=\S+ kind="formal_dinner"\n)",
           R"(WARN eros_engine_cpp: meal choice failed: .* session_id=\S+ kind="eat_together"\n)",
       }) {
    CAPTURE(line, log);
    CHECK(std::regex_search(log, std::regex(line)));
  }
}

// What she says goes out under what the pair recorded, with the choice that waits for its answer;
// the next judged turn finds it pending and asks nothing.
TEST_CASE("life_choice::an_ask_is_written_with_its_choice", "[db]") {
  Stage stage(answers("fake/primary", "一起去旅行吧"));
  stage.set({
      .status = "partner",
      .bond = 0.5,
      .judged = hot(3),
      .chemistry_scope = false,
      .sql = std::format(
          "INSERT INTO engine.chat_messages (session_id, role, content, metadata, sent_at) VALUES "
          "('{}', 'user', '周末干嘛', '{{\"tier\": \"plus\", \"user_timezone\": "
          "\"Asia/Singapore\", \"user_country\": \"SG\"}}', now() - interval '1 minute');",
          kSession),
  });
  stage.ask();
  CHECK(stage.text("SELECT concat_ws('|', content, assistant_action_type) FROM "
                   "engine.chat_messages WHERE metadata ? 'proactive'") ==
        "一起去旅行吧|proactive");
  CHECK(core::Value::parse(stage.text("SELECT metadata::text FROM engine.chat_messages WHERE "
                                      "metadata ? 'proactive'")) ==
        core::Value::parse(R"({"proactive":"life_choice","prompt_traits":[],"tier":"plus",
                               "user_timezone":"Asia/Singapore","user_country":"SG",
                               "memory_scope":"full","affinity_scope":{"trust":false,
                               "warmth":false,"tension":false,"intimacy":false,"intrigue":false,
                               "patience":false}})"));
  CHECK(stage.text("SELECT concat_ws('|', c.kind, c.status, m.content) FROM engine.life_choices c "
                   "JOIN engine.chat_messages m ON m.id = c.message_id") ==
        "travel_together|pending|一起去旅行吧");
  CHECK(
      stage.log().ends_with("INFO eros_engine_cpp: she suggested going away together session_id=" +
                            std::string(kSession) + "\n"));
  const std::size_t asked = stage.requests();
  stage.ask();
  CHECK(stage.requests() == asked);
  CHECK(stage.text("SELECT count(*)::text FROM engine.life_choices") == "1");
}

// A pair whose replies recorded no scopes reads as compatible.
TEST_CASE("life_choice::an_ask_without_recorded_scopes", "[db]") {
  Stage stage(answers("fake/primary", "一起去旅行吧"));
  stage.set({
      .status = "partner",
      .bond = 0.5,
      .judged = hot(3),
      .sql = "DELETE FROM engine.chat_messages;",
  });
  stage.ask();
  CHECK(core::Value::parse(
            stage.text("SELECT metadata->>'affinity_scope' FROM engine.chat_messages")) ==
        core::Value::parse(R"({"trust":true,"warmth":true,"tension":true,"intimacy":true,
                               "intrigue":true,"patience":true})"));
}

// The write takes an ask whose streak began where the newest choice before it ended, and no other.
TEST_CASE("life_choice::an_ask_after_an_answered_choice", "[db]") {
  Stage stage(answers("fake/primary", "好不好"));
  const std::string earlier = answered("bathe_together", "accepted", 1);
  const auto asked = [&stage] {
    return stage.text("SELECT string_agg(kind || ':' || status, ' ' ORDER BY asked_at) FROM "
                      "engine.life_choices");
  };
  stage.set({.status = "partner", .bond = 0.5, .judged = hot(3), .sql = earlier});
  stage.ask();
  CHECK(asked() == "bathe_together:accepted travel_together:pending");
  // The bail reads its anchor apart from the others.
  stage.set({.art = R"("loves_stealing": true)", .sql = police(kArrest, 40) + earlier});
  stage.ask();
  CHECK(asked() == "bathe_together:accepted bail_out:pending");
}

// The cold war's message is a plain one: no choice waits for an answer, and it goes out under the
// default scopes, whatever the pair recorded.
TEST_CASE("life_choice::a_cold_war_is_told", "[db]") {
  Stage stage(answers("fake/primary", "我现在不想跟你说话"));
  stage.set({.judged = turns(3, 0.5, 0.1, 1)});
  stage.ask();
  CHECK(stage.cold_war() == "entered|t");
  CHECK(stage.text("SELECT concat_ws('|', content, metadata->>'proactive', "
                   "metadata->'affinity_scope'->>'trust', metadata->'affinity_scope'->>'warmth') "
                   "FROM engine.chat_messages WHERE metadata ? 'proactive'") ==
        "我现在不想跟你说话|cold_war|false|true");
  CHECK(stage.text("SELECT count(*)::text FROM engine.life_choices") == "0");
  CHECK(stage.log().contains("a cold war started session_id="));
  CHECK_FALSE(stage.log().contains("nothing said"));
}

// Her model down: the ask is lost to this turn, the cold war stands.
TEST_CASE("life_choice::a_message_no_model_serves", "[db]") {
  Stage stage(fails("fake/primary", 503));
  stage.set({.status = "partner", .bond = 0.5, .judged = hot(3)});
  stage.ask();
  CHECK(std::regex_search(
      stage.log(), std::regex("WARN eros_engine_cpp: travel choice failed: .* session_id=")));
  CHECK(stage.text("SELECT count(*)::text FROM engine.life_choices") == "0");
  stage.set({.judged = turns(3, 0.5, 0.1, 1)});
  stage.ask();
  CHECK(std::regex_search(stage.log(), std::regex("WARN eros_engine_cpp: the cold war started, its "
                                                  "message failed: .* session_id=")));
  CHECK(stage.cold_war() == "entered|t");
}
