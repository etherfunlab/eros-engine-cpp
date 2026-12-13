// SPDX-License-Identifier: MIT
#include "eros/core/affinity.hpp"
#include "eros/core/json.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/time.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace eros::core;

namespace {

using enum RelationshipStatus;

using Words = std::pair<std::string_view, std::string_view>;

// `Option::unwrap`.
template <class T> T unwrap(const std::optional<T>& value) {
  if (!value) {
    throw std::logic_error("called `Option::unwrap()` on a `None` value");
  }
  return *value;
}

Json parse(std::string_view text) { return Json::parse(text); }

template <class T> T from_value(const Json& value) { return value.get<T>(); }

// The bytes serde_json prints for `text` read as a `T`.
template <class T> std::string round_trip(std::string_view text) {
  return Json(from_value<T>(parse(text))).dump();
}

std::vector<std::int16_t> levels(std::initializer_list<std::int16_t> newest_first) {
  return std::vector<std::int16_t>{newest_first};
}

Words words(const ComposedRelation& relation) { return Words{relation.key, relation.zh}; }

} // namespace

TEST_CASE("relationship::status_keys_round_trip_and_breakable_set") {
  const std::array<std::string_view, 8> keys{
      "none", "dating", "partner", "peer", "fwb", "situationship", "engaged", "ex",
  };
  for (std::size_t i = 0; i < keys.size(); ++i) {
    const RelationshipStatus s = RelationshipStatus_ALL[i];
    const std::string_view k = keys[i];
    REQUIRE(as_str(s) == k);
    REQUIRE(RelationshipStatus_parse(k) == std::optional<RelationshipStatus>{s});
    REQUIRE(Json(s).get<std::string>() == k);
  }
  REQUIRE(RelationshipStatus_parse("married") == std::nullopt);
  std::vector<RelationshipStatus> breakable;
  for (const RelationshipStatus s : RelationshipStatus_ALL) {
    if (is_breakable(s)) {
      breakable.push_back(s);
    }
  }
  const std::vector<RelationshipStatus> want{Dating, Partner, Fwb, Situationship, Engaged};
  REQUIRE(breakable == want);
}

TEST_CASE("relationship::settle_follows_the_transition_table") {
  const Timestamp now = utc_now();
  const auto at = [](RelationshipStatus status) {
    return Relationship{.status = status, .cold_war_since = std::nullopt};
  };
  const auto to = [&](StatusAsk ask, RelationshipStatus from,
                      bool ok) -> std::optional<RelationshipStatus> {
    const std::optional<Relationship> settled = settle(ask, at(from), ok, now);
    if (!settled) {
      return std::nullopt;
    }
    return settled->status;
  };
  // confess
  const std::array<std::pair<RelationshipStatus, RelationshipStatus>, 4> confess{
      {
          {None, Dating},
          {Ex, Dating},
          {Partner, Fwb},
          {Peer, Situationship},
      },
  };
  for (const auto& [from, won] : confess) {
    REQUIRE(to(StatusAsk::Confess, from, true) == std::optional<RelationshipStatus>{won});
    REQUIRE(to(StatusAsk::Confess, from, false) == std::optional<RelationshipStatus>{from});
  }
  for (const RelationshipStatus from : {Dating, Fwb, Situationship, Engaged}) {
    REQUIRE(to(StatusAsk::Confess, from, true) == std::nullopt);
  }
  // partner_up
  for (const RelationshipStatus from : {None, Ex, Peer}) {
    REQUIRE(to(StatusAsk::PartnerUp, from, true) == std::optional<RelationshipStatus>{Partner});
    REQUIRE(to(StatusAsk::PartnerUp, from, false) == std::optional<RelationshipStatus>{Peer});
  }
  for (const RelationshipStatus from : {Partner, Dating, Fwb, Situationship, Engaged}) {
    REQUIRE(to(StatusAsk::PartnerUp, from, true) == std::nullopt);
  }
  // propose
  for (const RelationshipStatus from : {Dating, Fwb, Situationship}) {
    REQUIRE(to(StatusAsk::Propose, from, true) == std::optional<RelationshipStatus>{Engaged});
    REQUIRE(to(StatusAsk::Propose, from, false) == std::optional<RelationshipStatus>{from});
  }
  for (const RelationshipStatus from : {None, Partner, Peer, Engaged, Ex}) {
    REQUIRE(to(StatusAsk::Propose, from, true) == std::nullopt);
  }
  // break_up
  for (const RelationshipStatus from : {Dating, Partner, Fwb, Situationship, Engaged}) {
    const Relationship under_way{.status = from, .cold_war_since = now};
    const Relationship accepted = unwrap(settle(StatusAsk::BreakUp, under_way, true, now));
    // an accept ends the cold war
    REQUIRE(accepted == Relationship{.status = Ex, .cold_war_since = std::nullopt});
    const Relationship refused = unwrap(settle(StatusAsk::BreakUp, at(from), false, now));
    REQUIRE(refused == Relationship{.status = from, .cold_war_since = now});
  }
  const Timestamp earlier = now - Duration::hours(5);
  const Relationship kept = unwrap(settle(
      StatusAsk::BreakUp, Relationship{.status = Dating, .cold_war_since = earlier}, false, now));
  // a cold war under way keeps its start
  REQUIRE(kept.cold_war_since == std::optional<Timestamp>{earlier});
  for (const RelationshipStatus from : {None, Peer, Ex}) {
    REQUIRE(to(StatusAsk::BreakUp, from, true) == std::nullopt);
  }
}

TEST_CASE("relationship::composed_relation_names_forty_one_cells_and_folds_tier_minus_one") {
  const std::array<std::int8_t, 7> bonds{-3, -2, 1, 2, 3, 4, 5};
  const std::array<std::int8_t, 6> chems{-2, 1, 2, 3, 4, 5};
  std::unordered_set<std::string_view> keys;
  for (const std::int8_t b : bonds) {
    for (const std::int8_t c : chems) {
      if (b == 1 && c == 1) {
        REQUIRE(composed_relation(b, c) == std::nullopt);
        continue;
      }
      const ComposedRelation r = unwrap(composed_relation(b, c));
      REQUIRE(keys.insert(r.key).second);
      for (const std::string_view word : {
               "伴侣",
               "伙伴",
               "同事",
               "前任",
               "未婚",
               "床伴",
               "好朋友",
               "快被磨光耐心的朋友",
               "没什么交情的人",
               "死对头",
           }) {
        REQUIRE(!r.zh.contains(word));
      }
    }
  }
  REQUIRE(keys.size() == 41);
  for (const std::int8_t b : bonds) {
    REQUIRE(composed_relation(b, -1) == composed_relation(b, 1));
  }
  for (const std::int8_t c : chems) {
    REQUIRE(composed_relation(-1, c) == composed_relation(1, c));
  }
}

TEST_CASE("relationship::composed_relation_spot_checks") {
  const auto cell = [](std::int8_t b, std::int8_t c) {
    return words(unwrap(composed_relation(b, c)));
  };
  REQUIRE((cell(3, 2) == Words{"more_than_friends", "友达以上"}));
  REQUIRE((cell(4, 4) == Words{"heart_lover", "知心爱人"}));
  REQUIRE((cell(5, 5) == Words{"destined", "命中注定的人"}));
  REQUIRE(cell(2, 1).second == "普通朋友");
  // Spec 2026-12-08-affinity-51-design.md §6.4: each new row and column.
  REQUIRE((cell(-3, -2) == Words{"estranged_couple", "怨偶"}));
  REQUIRE((cell(-3, 1) == Words{"arch_enemies", "宿敌"}));
  REQUIRE((cell(-3, 5) == Words{"life_and_death_foes", "生死冤家"}));
  REQUIRE((cell(-2, 1) == Words{"incompatible_company", "话不投机之人"}));
  REQUIRE((cell(-2, 4) == Words{"bickering_sweethearts", "欢喜冤家"}));
  REQUIRE((cell(1, -2) == Words{"one_meeting_grudge", "一面之怨"}));
  REQUIRE((cell(5, -2) == Words{"aching_kindred_souls", "意难平的灵魂至交"}));
  // Out of range clamps to each line's ends.
  REQUIRE(cell(-9, -9) == cell(-3, -2));
  REQUIRE(cell(9, 9) == cell(5, 5));
  REQUIRE(cell(-3, -3) == cell(-3, -2));
}

// Spec 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md
// §3.1.
TEST_CASE("relationship::ex_relation_names_twelve_cells_and_folds_tier_minus_one") {
  using Row = std::array<Words, 4>;
  struct Band {
    std::vector<std::int8_t> bonds;
    Row row;
  };
  const std::vector<Band> table{
      Band{
          .bonds = {-3, -2},
          .row =
              Row{
                  {
                      {"severed_ex", "恩断义绝之人"},
                      {"estranged_ex", "形同陌路之人"},
                      {"ill_fated_ex", "孽缘未了之人"},
                      {"love_hate_ex", "相爱相杀的旧人"},
                  },
              },
      },
      Band{
          .bonds = {-1, 1, 2},
          .row =
              Row{
                  {
                      {"bitter_ex", "不欢而散的旧人"},
                      {"parted_ex", "一别两宽的故人"},
                      {"lingering_ex", "藕断丝连的旧人"},
                      {"rekindled_ex", "旧情复燃的人"},
                  },
              },
      },
      Band{
          .bonds = {3, 4, 5},
          .row =
              Row{
                  {
                      {"entangled_ex", "剪不断理还乱的故人"},
                      {"amicable_ex", "好聚好散的老友"},
                      {"tender_ex", "余情未了的故人"},
                      {"mending_ex", "只差破镜重圆的人"},
                  },
              },
      },
  };
  const std::array<std::vector<std::int8_t>, 4> chem_bands{{{-2}, {-1, 1}, {2, 3}, {4, 5}}};
  std::unordered_set<std::string_view> keys;
  for (const auto& [bonds, row] : table) {
    for (std::size_t i = 0; i < row.size(); ++i) {
      const auto& [key, zh] = row[i];
      REQUIRE(keys.insert(key).second);
      for (const std::string_view word : {"伴侣", "伙伴", "同事", "前任", "未婚", "床伴"}) {
        REQUIRE(!zh.contains(word));
      }
      for (const std::int8_t b : bonds) {
        for (const std::int8_t c : chem_bands[i]) {
          REQUIRE((words(ex_relation(b, c)) == Words{key, zh}));
        }
      }
    }
  }
  REQUIRE(keys.size() == 12);
  const std::array<std::int8_t, 7> bonds{-3, -2, 1, 2, 3, 4, 5};
  const std::array<std::int8_t, 6> chems{-2, 1, 2, 3, 4, 5};
  for (const std::int8_t b : bonds) {
    REQUIRE(ex_relation(b, -1) == ex_relation(b, 1));
  }
  for (const std::int8_t c : chems) {
    REQUIRE(ex_relation(-1, c) == ex_relation(1, c));
  }
  // `0` reads as tier 1; out of range clamps to each line's ends.
  REQUIRE(ex_relation(0, 0) == ex_relation(1, 1));
  REQUIRE(ex_relation(-9, -9) == ex_relation(-3, -2));
  REQUIRE(ex_relation(9, 9) == ex_relation(5, 5));
}

TEST_CASE("relationship::relation_name_reads_the_ex_table_only_at_ex") {
  const std::array<std::int8_t, 8> tiers{-3, -2, -1, 1, 2, 3, 4, 5};
  for (const RelationshipStatus status : RelationshipStatus_ALL) {
    for (const std::int8_t b : tiers) {
      for (const std::int8_t c : tiers) {
        const std::optional<ComposedRelation> named = relation_name(status, b, c);
        if (status == Ex) {
          REQUIRE(named == std::optional<ComposedRelation>{ex_relation(b, c)});
        } else {
          REQUIRE(named == composed_relation(b, c));
        }
      }
    }
  }
  // Two strangers have no composed relation; two exes have a name.
  REQUIRE(unwrap(relation_name(Ex, 1, 1)).key == "parted_ex");
  REQUIRE(relation_name(None, 1, 1) == std::nullopt);
}

TEST_CASE("relationship::the_higher_tier_leads_and_a_tie_goes_to_the_higher_score") {
  // bond (trust+intrigue)/2, chemistry (intimacy+tension)/2
  const auto a = [](double trust, double intimacy) {
    Affinity x = Affinity::unrecorded();
    x.trust = trust;
    x.intrigue = trust;
    x.intimacy = intimacy;
    x.tension = intimacy;
    return x;
  };
  REQUIRE(leading_line(a(0.40, 0.70)) == AffinityLine::Chemistry); // 3 vs 4
  REQUIRE(leading_line(a(0.70, 0.40)) == AffinityLine::Bond);
  REQUIRE(leading_line(a(0.40, 0.45)) == AffinityLine::Chemistry); // both tier 3
  REQUIRE(leading_line(a(0.45, 0.40)) == AffinityLine::Bond);
  // an exact tie is bond's
  REQUIRE(leading_line(a(0.40, 0.40)) == AffinityLine::Bond);
}

TEST_CASE("relationship::patience_streaks") {
  // newest first
  REQUIRE(cold_war_starts(levels({1, 1, 1})));
  REQUIRE(!cold_war_starts(levels({1, 1})));
  REQUIRE(!cold_war_starts(levels({1, 1, 2, 1})));
  REQUIRE(cold_war_starts(levels({1, 2, 1, 1, 2, 1, 1})));     // five of seven
  REQUIRE(!cold_war_starts(levels({1, 2, 1, 1, 2, 1, 2})));    // four of seven
  REQUIRE(!cold_war_starts(levels({2, 1, 1, 1, 1, 2, 2, 1}))); // only the newest seven count
  REQUIRE(cold_war_ends(levels({2, 3, 2}), std::nullopt));
  REQUIRE(!cold_war_ends(levels({2, 3}), std::nullopt));
  REQUIRE(!cold_war_ends(levels({2, 1, 2}), std::nullopt));
  REQUIRE(wants_break_up(levels({1, 1, 1, 3})));
  REQUIRE(!wants_break_up(levels({1, 1})));
}

// Spec 2026-12-09-card-v1-6-1-design.md §4.2, §4.3.
TEST_CASE("relationship::attachment_sets_the_three_counts") {
  const std::optional<bool> avoidant = true;
  const std::optional<bool> secure = std::nullopt;
  const std::optional<bool> anxious = false;
  const std::array<std::size_t, 3> streak{
      status_ask_streak(avoidant),
      status_ask_streak(secure),
      status_ask_streak(anxious),
  };
  const std::array<std::size_t, 3> want_streak{5, 3, 2};
  REQUIRE(streak == want_streak);
  const std::array<std::size_t, 3> hits{
      propose_hits(avoidant),
      propose_hits(secure),
      propose_hits(anxious),
  };
  const std::array<std::size_t, 3> want_hits{7, 5, 3};
  REQUIRE(hits == want_hits);
  const std::array<std::size_t, 3> ends{
      cold_war_end_streak(avoidant),
      cold_war_end_streak(secure),
      cold_war_end_streak(anxious),
  };
  const std::array<std::size_t, 3> want_ends{4, 3, 2};
  REQUIRE(ends == want_ends);
}

TEST_CASE("relationship::a_cold_war_ends_sooner_for_the_anxious_and_later_for_the_avoidant") {
  const std::optional<bool> avoidant = true;
  const std::optional<bool> anxious = false;
  REQUIRE(cold_war_ends(levels({2, 3}), anxious));
  REQUIRE(cold_war_ends(levels({2, 3, 1}), anxious)); // only the newest two
  REQUIRE(!cold_war_ends(levels({2}), anxious));
  REQUIRE(!cold_war_ends(levels({2, 1}), anxious));
  REQUIRE(!cold_war_ends(levels({2, 3, 2}), avoidant));
  REQUIRE(cold_war_ends(levels({2, 3, 2, 2}), avoidant));
  REQUIRE(!cold_war_ends(levels({2, 3, 2, 1}), avoidant));
  REQUIRE(!cold_war_ends(levels({}), avoidant));
}

TEST_CASE("relationship::her_sleep_ask_is_sex_for_couples_and_close_partners") {
  for (const RelationshipStatus s : {Dating, Engaged, Fwb, Situationship}) {
    REQUIRE(sleep_ask_is_sex(s, 3));
  }
  REQUIRE(!sleep_ask_is_sex(Partner, 3));
  REQUIRE(sleep_ask_is_sex(Partner, 4));
  for (const RelationshipStatus s : {None, Peer, Ex}) {
    REQUIRE(!sleep_ask_is_sex(s, 5));
  }
}

// ---- Wire strings, rejection and JSON shapes ----

TEST_CASE("relationship::RelationshipStatus wire string table round-trips") {
  const auto table = std::to_array<Wire<RelationshipStatus>>({
      {None, "none"},
      {Dating, "dating"},
      {Partner, "partner"},
      {Peer, "peer"},
      {Fwb, "fwb"},
      {Situationship, "situationship"},
      {Engaged, "engaged"},
      {Ex, "ex"},
  });
  for (const auto& [status, wire] : table) {
    REQUIRE(Json(status).get<std::string>() == wire);
    REQUIRE(from_value<RelationshipStatus>(Json(std::string{wire})) == status);
  }
}

TEST_CASE("relationship::RelationshipStatus rejects an unknown wire string") {
  REQUIRE_THROWS_AS(from_value<RelationshipStatus>(Json(std::string{"no_such_variant"})),
                    Json::exception);
  REQUIRE_THROWS_AS(from_value<RelationshipStatus>(Json(std::string{"Dating"})), Json::exception);
  REQUIRE_THROWS_AS(from_value<RelationshipStatus>(Json(1)), Json::exception);
}

TEST_CASE("relationship::Relationship rejects a missing required field") {
  const Json valid = parse(R"({"status": "dating", "cold_war_since": "2026-12-01T09:00:00Z"})");
  REQUIRE_NOTHROW(from_value<Relationship>(valid));
  Json broken = valid;
  broken.erase("status");
  REQUIRE_THROWS_AS(from_value<Relationship>(broken), Json::exception);
  REQUIRE_THROWS_AS(from_value<Relationship>(parse("[]")), Json::exception);
  // The option is the one carrier of the flag: absent and null both read as no cold war.
  Json trimmed = valid;
  trimmed.erase("cold_war_since");
  REQUIRE(from_value<Relationship>(trimmed) == Relationship{.status = Dating});
  Json nulled = valid;
  nulled["cold_war_since"] = Json(nullptr);
  REQUIRE(from_value<Relationship>(nulled) == Relationship{.status = Dating});
  Json mistyped = valid;
  mistyped["cold_war_since"] = 5;
  REQUIRE_THROWS_AS(from_value<Relationship>(mistyped), Json::exception);
}

TEST_CASE("relationship::a Relationship writes null for no cold war and reads an offset as UTC") {
  REQUIRE(Json(Relationship{}).dump() == R"({"status":"none","cold_war_since":null})");
  const auto nine = Timestamp::with_ymd_and_hms(2026, 12, 1, 9, 0, 0);
  if (!nine) {
    throw std::logic_error("No such local time");
  }
  const Relationship at{.status = Partner, .cold_war_since = *nine + Duration::microseconds(5'000)};
  const Json j = Json(at);
  REQUIRE(j.dump() == R"({"status":"partner","cold_war_since":"2026-12-01T09:00:00.005Z"})");
  REQUIRE(from_value<Relationship>(j) == at);
  const auto shifted = from_value<Relationship>(
      parse(R"({"status": "partner", "cold_war_since": "2026-12-01T17:00:00.005+08:00"})"));
  REQUIRE(shifted == at);
  REQUIRE(at.cold_war());
  REQUIRE(!Relationship{}.cold_war());
}

TEST_CASE("relationship::a Relationship ignores fields it does not know") {
  const auto r = from_value<Relationship>(parse(R"({"status": "ex", "since": 3})"));
  REQUIRE(r == Relationship{.status = Ex});
}

TEST_CASE("relationship::every status reads the same way in the judge and the prompt") {
  const std::array<std::string_view, 8> names{
      "未确定", "伴侣", "伙伴", "同事", "床伴", "同事，私下在交往", "已订婚", "前任",
  };
  for (std::size_t i = 0; i < names.size(); ++i) {
    REQUIRE(zh(RelationshipStatus_ALL[i]) == names[i]);
  }
}

TEST_CASE("relationship::each ask can be made from exactly the statuses its table names") {
  const auto asked = [](StatusAsk ask) {
    std::vector<RelationshipStatus> from;
    for (const RelationshipStatus s : RelationshipStatus_ALL) {
      if (asked_from(ask, s)) {
        from.push_back(s);
      }
    }
    return from;
  };
  using Statuses = std::vector<RelationshipStatus>;
  REQUIRE(asked(StatusAsk::Confess) == Statuses{None, Partner, Peer, Ex});
  REQUIRE(asked(StatusAsk::PartnerUp) == Statuses{None, Peer, Ex});
  REQUIRE(asked(StatusAsk::Propose) == Statuses{Dating, Fwb, Situationship});
  REQUIRE(asked(StatusAsk::BreakUp) == Statuses{Dating, Partner, Fwb, Situationship, Engaged});
}

TEST_CASE("relationship::a refused partner-up leaves the cold war alone and a refusal keeps it") {
  const Timestamp now = utc_now();
  const Timestamp earlier = now - Duration::hours(2);
  const Relationship from{.status = None, .cold_war_since = earlier};
  REQUIRE(unwrap(settle(StatusAsk::PartnerUp, from, true, now)) ==
          Relationship{.status = Partner, .cold_war_since = earlier});
  REQUIRE(unwrap(settle(StatusAsk::PartnerUp, from, false, now)) ==
          Relationship{.status = Peer, .cold_war_since = earlier});
  REQUIRE(unwrap(settle(StatusAsk::Confess, from, true, now)) ==
          Relationship{.status = Dating, .cold_war_since = earlier});
  REQUIRE(settle(StatusAsk::Propose, from, true, now) == std::nullopt);
}

TEST_CASE("relationship::the patience windows are the ones the rules name") {
  REQUIRE(LOWEST_PATIENCE == 1);
  REQUIRE(COLD_WAR_WINDOW == 7);
  // The window caps the five-of-N rule at the newest seven: older levels are not read.
  REQUIRE(!cold_war_starts(levels({1, 2, 1, 2, 1, 2, 2, 1, 1})));
  REQUIRE(cold_war_starts(levels({1, 1, 2, 1, 2, 1, 1, 2})));
  REQUIRE(!cold_war_starts(levels({})));
}

// The whole composed table, cell by cell, in bond-row and chemistry-column order.
TEST_CASE("relationship::the composed table carries every cell as written") {
  const std::array<std::int8_t, 7> bonds{-3, -2, 1, 2, 3, 4, 5};
  const std::array<std::int8_t, 6> chems{-2, 1, 2, 3, 4, 5};
  const auto table = std::to_array<std::array<Words, 6>>({
      std::to_array<Words>({
          {"estranged_couple", "怨偶"},
          {"arch_enemies", "宿敌"},
          {"dangerous_rivals", "危情宿敌"},
          {"love_hexed_enemies", "情蛊宿敌"},
          {"tormented_lovers", "孽侣"},
          {"life_and_death_foes", "生死冤家"},
      }),
      std::to_array<Words>({
          {"rift_marred_pair", "嫌怨之交"},
          {"incompatible_company", "话不投机之人"},
          {"bantering_mock_foes", "打情骂俏之人"},
          {"fated_nemeses", "天生克星"},
          {"bickering_sweethearts", "欢喜冤家"},
          {"lifelong_exasperating_loves", "老冤家"},
      }),
      std::to_array<Words>({
          {"one_meeting_grudge", "一面之怨"},
          {"", ""},
          {"flirtatious_stranger", "眉来眼去的人"},
          {"heady_stranger", "让你上头的陌生人"},
          {"fling", "露水情人"},
          {"love_at_first_sight", "一见倾心的人"},
      }),
      std::to_array<Words>({
          {"piqued_friends", "薄怨之友"},
          {"casual_friend", "普通朋友"},
          {"flirtatious_buddy", "暧昧搭子"},
          {"cherished_crush", "心头好"},
          {"fast_burning_lover", "干柴烈火之人"},
          {"dizzying_blind_love", "神魂颠倒之人"},
      }),
      std::to_array<Words>({
          {"resentful_close_friends", "怀怨故交"},
          {"best_buddy", "死党"},
          {"more_than_friends", "友达以上"},
          {"almost_lovers", "恋人未满"},
          {"fond_close_sweetheart", "两情相悦的人"},
          {"inseparable", "难分难舍的人"},
      }),
      std::to_array<Words>({
          {"brooding_confidants", "耿耿于怀的知己"},
          {"kindred_spirit", "知音"},
          {"knowing_confidant", "心照不宣的知己"},
          {"smitten_confidant", "暗生情愫的知己"},
          {"heart_lover", "知心爱人"},
          {"beloved", "挚爱"},
      }),
      std::to_array<Words>({
          {"aching_kindred_souls", "意难平的灵魂至交"},
          {"lifelong_kindred_spirit", "莫逆之交"},
          {"stirred_kindred", "动了心的灵魂之交"},
          {"platonic_love", "柏拉图式的爱人"},
          {"destined_lover", "灵犀恋人"},
          {"destined", "命中注定的人"},
      }),
  });
  for (std::size_t row = 0; row < bonds.size(); ++row) {
    for (std::size_t col = 0; col < chems.size(); ++col) {
      const std::optional<ComposedRelation> cell = composed_relation(bonds[row], chems[col]);
      if (bonds[row] == 1 && chems[col] == 1) {
        REQUIRE(cell == std::nullopt);
      } else {
        REQUIRE(words(unwrap(cell)) == table[row][col]);
      }
    }
  }
}

TEST_CASE("relationship::Relationship reads serde's positional array, with the option required") {
  REQUIRE(round_trip<Relationship>(R"(["dating",null])") ==
          R"({"status":"dating","cold_war_since":null})");
  REQUIRE(round_trip<Relationship>(R"(["dating","2026-12-13T08:00:00+08:00"])") ==
          R"({"status":"dating","cold_war_since":"2026-12-13T00:00:00Z"})");
  // An `Option` without `default` is a missing field when the object leaves it out, a position
  // that cannot be left out when an array does.
  REQUIRE(round_trip<Relationship>(R"({"status":"dating"})") ==
          R"({"status":"dating","cold_war_since":null})");
  REQUIRE_THROWS_AS(from_value<Relationship>(parse(R"(["dating"])")), Json::exception);
  REQUIRE_THROWS_AS(from_value<Relationship>(parse(R"(["dating",null,null])")), Json::exception);
}
