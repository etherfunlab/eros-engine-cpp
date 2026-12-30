// SPDX-License-Identifier: MIT
#include "needs_internal.hpp"

#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/types_fwd.hpp"
#include "support/sorted_dump.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

using namespace eros::core;

namespace {

using enum NeedLevel;

using Drift = std::pair<NeedLevel, double>;
using Moves = std::pair<std::int8_t, std::int8_t>;

constexpr double NAN_HOURS = std::numeric_limits<double>::quiet_NaN();
constexpr double INF_HOURS = std::numeric_limits<double>::infinity();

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

Needs all(NeedLevel level) {
  return Needs{.social = level, .emotional = level, .outing = Mid, .indulgence = Mid};
}

Habits habits(std::size_t true_keys) {
  const auto set = [true_keys](std::size_t i) { return std::optional<bool>{i < true_keys}; };
  return Habits{
      .smoking = set(0),
      .alcoholic = set(1),
      .drug = set(2),
      .coffee = set(3),
      .gluttony = set(4),
  };
}

Needs at_rest() {
  return Needs{.social = High, .emotional = Mid, .outing = Mid, .indulgence = Mid};
}

Needs only(NeedLevel outing, NeedLevel indulgence) {
  return Needs{.social = Mid, .emotional = Mid, .outing = outing, .indulgence = indulgence};
}

// The `give` action of `item`, as a user turn carries it.
UserAction give(GivenItem item) {
  return UserAction{UserAction::Give{.item = item, .name = std::nullopt, .quantity = 1}};
}

} // namespace

TEST_CASE("needs::no_time_or_negative_time_changes_nothing") {
  for (const NeedLevel level : {Low, Mid, High}) {
    REQUIRE(carried(all(level), 0.0, Habits{}) == all(level));
    REQUIRE(carried(all(level), -5.0, Habits{}) == all(level));
  }
}

// Each need: (field, start level, hours, expected level).
TEST_CASE("needs::each_need_drifts_toward_its_resting_level") {
  struct Case {
    NeedLevel Needs::* field;
    NeedLevel from;
    double hours;
    NeedLevel want;
  };
  const auto cases = std::to_array<Case>({
      {.field = &Needs::social, .from = Low, .hours = 11.9, .want = Low},
      {.field = &Needs::social, .from = Low, .hours = 12.0, .want = Mid},
      {.field = &Needs::social, .from = Low, .hours = 24.0, .want = High},
      {.field = &Needs::emotional, .from = High, .hours = 11.9, .want = High},
      {.field = &Needs::emotional, .from = High, .hours = 12.0, .want = Mid},
      {.field = &Needs::emotional, .from = Low, .hours = 1000.0, .want = Mid},
  });
  for (const auto& [field, from, hours, want] : cases) {
    REQUIRE(carried(all(from), hours, Habits{}).*field == want);
  }
}

TEST_CASE("needs::next_change_is_none_when_every_need_is_at_rest") {
  for (const double hours : {0.0, 5.0, 1000.0}) {
    REQUIRE(next_change(at_rest(), hours, Habits{}) == std::nullopt);
  }
}

// (rated, hours since the rating, expected hours of the next change).
TEST_CASE("needs::next_change_is_the_earliest_pending_step") {
  Needs social_low = at_rest();
  social_low.social = Low;
  Needs emotional_high = at_rest();
  emotional_high.emotional = High;
  Needs social_low_outing_high = at_rest();
  social_low_outing_high.social = Low;
  social_low_outing_high.outing = High;
  const auto cases = std::to_array<std::tuple<Needs, double, std::optional<double>>>({
      {social_low, 0.0, 12.0},
      {social_low, -2.0, 12.0},
      {social_low, 13.0, 24.0},
      {social_low, 24.0, std::nullopt},
      {emotional_high, 3.0, 12.0},
      {emotional_high, 12.0, std::nullopt},
      {social_low_outing_high, 1.0, 8.0},
      {social_low_outing_high, 9.0, 12.0},
      {social_low_outing_high, 13.0, 24.0},
  });
  for (const auto& [rated, hours, want] : cases) {
    REQUIRE(next_change(rated, hours, Habits{}) == want);
  }
}

// At the reported hour, `carried` returns different levels; just before it, the same ones.
TEST_CASE("needs::next_change_agrees_with_carried") {
  const Needs rated{.social = Mid, .emotional = Low, .outing = High, .indulgence = Low};
  double hours = 0.0;
  while (const auto at = next_change(rated, hours, Habits{})) {
    REQUIRE(carried(rated, *at - 0.001, Habits{}) == carried(rated, hours, Habits{}));
    REQUIRE(carried(rated, *at, Habits{}) != carried(rated, hours, Habits{}));
    hours = *at;
  }
  REQUIRE(carried(rated, hours, Habits{}) == carried(rated, 1000.0, Habits{}));
}

TEST_CASE("needs::needs_serde_shape") {
  const Needs n{.social = Low, .emotional = Mid, .outing = High, .indulgence = Low};
  const Json v = Json(n);
  REQUIRE(sorted_dump(v) ==
          sorted_dump(parse(
              R"({"social": "low", "emotional": "mid", "outing": "high", "indulgence": "low"})")));
  REQUIRE(from_value<Needs>(v) == n);
  REQUIRE_THROWS_AS(from_value<Needs>(parse(R"({"social": "low"})")), Json::exception);
  REQUIRE_THROWS_AS(from_value<Needs>(parse(R"({"social": "medium", "emotional": "mid"})")),
                    Json::exception);
}

// Rows written before `hunger` and `stamina` were removed keep reading; the two keys are ignored.
TEST_CASE("needs::a_rating_stored_with_hunger_and_stamina_still_reads") {
  const Json four =
      parse(R"({"hunger": "high", "social": "low", "stamina": "mid", "emotional": "high"})");
  REQUIRE(from_value<Needs>(four) ==
          Needs{.social = Low, .emotional = High, .outing = Mid, .indulgence = Mid});
  const Json six = parse(R"({"hunger": "high", "social": "low", "stamina": "mid",
                             "emotional": "high", "outing": "low", "indulgence": "high"})");
  REQUIRE(from_value<Needs>(six) ==
          Needs{.social = Low, .emotional = High, .outing = Low, .indulgence = High});
  REQUIRE_THROWS_AS(from_value<Needs>(parse(R"({"hunger": "high", "stamina": "mid"})")),
                    Json::exception);
}

TEST_CASE("needs::outing_drifts_to_mid_every_8h") {
  for (std::size_t n = 0; n <= 3; ++n) {
    for (const auto& [from, hours, want] : std::to_array<std::tuple<NeedLevel, double, NeedLevel>>({
             {Low, 7.9, Low},
             {Low, 8.0, Mid},
             {High, 8.0, Mid},
             {High, 1000.0, Mid},
         })) {
      REQUIRE(carried(only(from, Mid), hours, habits(n)).outing == want);
    }
  }
}

// (habits, start level, hours, expected level).
TEST_CASE("needs::indulgence_drift_follows_the_habit_count") {
  const auto cases = std::to_array<std::tuple<Habits, NeedLevel, double, NeedLevel>>({
      {Habits(), High, 8.0, Mid},
      {Habits(), Low, 1000.0, Mid},
      {habits(0), High, 8.0, Mid},
      {habits(0), Low, 1000.0, Mid},
      {habits(1), Low, 11.9, Low},
      {habits(1), Low, 12.0, Mid},
      {habits(1), Low, 24.0, High},
      {habits(2), Low, 8.0, Mid},
      {habits(2), Low, 16.0, High},
      {habits(3), Low, 4.0, Mid},
      {habits(3), Mid, 4.0, High},
      {habits(3), High, 1000.0, High},
      {habits(4), Low, 4.0, Mid},
      {habits(4), Mid, 4.0, High},
  });
  for (const auto& [h, from, hours, want] : cases) {
    REQUIRE(carried(only(Mid, from), hours, h).indulgence == want);
  }
}

TEST_CASE("needs::next_change_follows_the_habit_count") {
  Needs rested = only(Mid, Low);
  rested.social = High;
  REQUIRE(next_change(rested, 0.0, habits(0)) == 8.0);
  REQUIRE(next_change(rested, 0.0, habits(1)) == 12.0);
  REQUIRE(next_change(rested, 5.0, habits(3)) == 8.0);
  REQUIRE(next_change(rested, 8.0, habits(3)) == std::nullopt);
}

// (item, expected social / indulgence after the move), the judge abstaining. A dish loosens her up
// like what she is hooked on (spec 2026-11-08 §3); jewelry moves nothing.
TEST_CASE("needs::each_item_moves_its_needs_one_level_from_the_baseline") {
  using enum GivenItem;
  const Needs base = all(Mid);
  const auto cases = std::to_array<std::pair<GivenItem, std::pair<NeedLevel, NeedLevel>>>({
      {Cigarette, {High, High}},
      {Alcohol, {High, High}},
      {Herb, {High, High}},
      {Cuisine, {High, High}},
      {Medicine, {Low, Low}},
      {Coffee, {Low, Low}},
  });
  for (const auto& [item, expected] : cases) {
    const Needs got = unwrap(after_give(base, std::nullopt, item));
    REQUIRE(got.social == expected.first);
    REQUIRE(got.indulgence == expected.second);
    // The rest are left alone.
    REQUIRE(got.emotional == Mid);
    REQUIRE(got.outing == Mid);
  }
  REQUIRE(after_give(base, std::nullopt, Jewelry) == std::nullopt);
}

// A vehicle or a horse is a valuable: it moves no need and no habit reads it, whatever the judge
// rated.
TEST_CASE("needs::a_vehicle_or_a_horse_moves_nothing") {
  using enum GivenItem;
  const Needs judged = all(High);
  for (const GivenItem item : {Car, Motorcycle, Boat, Horse}) {
    REQUIRE(after_give(all(Mid), std::nullopt, item) == std::nullopt);
    REQUIRE(after_give(all(Mid), judged, item) == judged);
    REQUIRE(after_give(std::nullopt, std::nullopt, item) == std::nullopt);
    REQUIRE(habits(5).uses(item) == std::nullopt);
  }
}

// Plain food moves no need: the judge's rating passes through, and without one there is nothing to
// write.
TEST_CASE("needs::food_moves_no_need") {
  REQUIRE(after_give(all(Mid), std::nullopt, GivenItem::Food) == std::nullopt);
  REQUIRE(after_give(all(Mid), all(High), GivenItem::Food) == all(High));
}

TEST_CASE("needs::moves_clamp_at_the_ends") {
  Needs floor = all(Mid);
  floor.social = Low;
  floor.indulgence = Low;
  Needs got = unwrap(after_give(floor, std::nullopt, GivenItem::Medicine));
  REQUIRE(got.social == Low);
  REQUIRE(got.indulgence == Low);
  Needs ceiling = all(Mid);
  ceiling.social = High;
  ceiling.indulgence = High;
  got = unwrap(after_give(ceiling, std::nullopt, GivenItem::Alcohol));
  REQUIRE(got.social == High);
  REQUIRE(got.indulgence == High);
}

TEST_CASE("needs::the_judge_is_overridden_on_moved_needs_and_kept_on_the_rest") {
  // The judge saw the drink and already raised social low -> high.
  Needs baseline = all(Mid);
  baseline.social = Low;
  const Needs judged{.social = High, .emotional = Low, .outing = High, .indulgence = Low};
  const Needs got = unwrap(after_give(baseline, judged, GivenItem::Alcohol));
  // baseline low +1; the judge's high would count the drink twice
  REQUIRE(got.social == Mid);
  // baseline mid +1
  REQUIRE(got.indulgence == High);
  // the judge's
  REQUIRE(got.emotional == Low);
  REQUIRE(got.outing == High);
}

TEST_CASE("needs::a_valuable_passes_the_judge_through") {
  const Needs judged = all(High);
  REQUIRE(after_give(all(Mid), judged, GivenItem::Watch) == judged);
  // nothing to write
  REQUIRE(after_give(all(Mid), std::nullopt, GivenItem::Watch) == std::nullopt);
}

// Spec 2026-12-10-one-pass-over-the-worlds-the-nature-class-world-rules-four-give-items-and-two-
// life-events-design.md §6: an instrument and an album move no need.
TEST_CASE("needs::an_instrument_and_an_album_move_no_need") {
  const Needs judged = all(High);
  for (const GivenItem item : {
           GivenItem::Instrument,
           GivenItem::Cassette,
           GivenItem::Cd,
           GivenItem::Vinyl,
           GivenItem::Shoes,
       }) {
    REQUIRE(give_move(item) == std::nullopt);
    REQUIRE(after_give(all(Mid), judged, item) == judged);
    REQUIRE(after_give(all(Mid), std::nullopt, item) == std::nullopt);
  }
}

TEST_CASE("needs::without_a_baseline_the_judge_is_written_unshifted_or_nothing") {
  const Needs judged = all(High);
  REQUIRE(after_give(std::nullopt, judged, GivenItem::Alcohol) == judged);
  REQUIRE(after_give(std::nullopt, std::nullopt, GivenItem::Alcohol) == std::nullopt);
}

TEST_CASE("needs::habits_count_and_uses") {
  REQUIRE(Habits{}.count_true() == 0);
  REQUIRE(habits(0).count_true() == 0);
  REQUIRE(habits(2).count_true() == 2);
  REQUIRE(habits(4).count_true() == 4);
  const Habits h{
      .smoking = true,
      .alcoholic = false,
      .drug = std::nullopt,
      .coffee = false,
      .gluttony = std::nullopt,
  };
  REQUIRE(h.uses(GivenItem::Cigarette) == true);
  REQUIRE(h.uses(GivenItem::Alcohol) == false);
  REQUIRE(h.uses(GivenItem::Herb) == std::nullopt);
  REQUIRE(h.uses(GivenItem::Coffee) == false);
  REQUIRE(h.uses(GivenItem::Tea) == std::nullopt);
}

TEST_CASE("needs::a_dessert_moves_needs_as_a_dish_does_and_a_soup_moves_none") {
  REQUIRE(after_give(all(Mid), std::nullopt, GivenItem::Dessert) ==
          after_give(all(Mid), std::nullopt, GivenItem::Cuisine));
  REQUIRE(after_give(all(Mid), std::nullopt, GivenItem::Dessert).has_value());
  REQUIRE(after_give(all(Mid), std::nullopt, GivenItem::Soup) == std::nullopt);
}

TEST_CASE("needs::the_three_tastes_are_habits_and_diet_is_not") {
  const Habits h{
      .sugar = true,
      .salty = true,
      .spicy = true,
      .diet = true,
  };
  REQUIRE(h.count_true() == 3);
  REQUIRE(h.uses(GivenItem::Dessert) == true);
  REQUIRE(h.uses(GivenItem::Soup) == std::nullopt);
  REQUIRE(indulgence_drift(h) == Drift{High, 4.0});
  const Habits dieting{.diet = true};
  REQUIRE(dieting.count_true() == 0);
}

TEST_CASE("needs::what_takes_the_roll") {
  using enum GivenItem;
  const Habits diet{
      .gluttony = true,
      .sugar = true,
      .diet = true,
  };
  for (const GivenItem i : {Food, Cuisine, Dessert}) {
    REQUIRE(diet.rolls_on(i));
  }
  for (const GivenItem i : {Soup, SoftDrink, Tea, Coffee, Alcohol, Flower}) {
    REQUIRE(!diet.rolls_on(i));
  }
  for (const std::optional<bool> d : {std::optional<bool>{false}, std::optional<bool>{}}) {
    const Habits h{.diet = d};
    for (const GivenItem i : {Food, Cuisine, Dessert}) {
      REQUIRE(!h.rolls_on(i));
    }
  }
  const Habits no_sugar{.sugar = false};
  REQUIRE((no_sugar.rolls_on(Dessert) && !no_sugar.rolls_on(Food)));
  for (const Habits& h : {Habits{.salty = false}, Habits{.spicy = false}}) {
    for (const GivenItem i : {Food, Cuisine, Dessert, Soup}) {
      REQUIRE(!h.rolls_on(i));
    }
  }
}

TEST_CASE("needs::five_habits_drift_at_the_fastest_pace") {
  REQUIRE(habits(5).count_true() == 5);
  REQUIRE(indulgence_drift(habits(5)) == indulgence_drift(habits(3)));
}

// `ice` is the habit for an ice treat, which a diet rolls on as it does a dessert, and which moves
// her needs as a dessert does (spec 2026-12-06-together-actions-dances-items-habits-and-lucky-
// color-design.md §4.2, §5).
TEST_CASE("needs::an_ice_treat_reads_ice_and_diet") {
  const Habits no_ice{.ice = false};
  REQUIRE(no_ice.rolls_on(GivenItem::IceTreat));
  REQUIRE(!no_ice.rolls_on(GivenItem::Dessert));
  const Habits dieting{.ice = true, .diet = true};
  REQUIRE(dieting.rolls_on(GivenItem::IceTreat));
  REQUIRE(!Habits{}.rolls_on(GivenItem::IceTreat));
  REQUIRE(Habits{.ice = true}.uses(GivenItem::IceTreat) == true);
  for (const Needs& base : {all(Low), all(Mid), all(High)}) {
    REQUIRE(after_give(base, std::nullopt, GivenItem::IceTreat) ==
            after_give(base, std::nullopt, GivenItem::Dessert));
  }
}

// The ten habits count toward the drift; `hotpot` is the key of no item.
TEST_CASE("needs::hotpot_and_ice_are_habits") {
  const Habits h{.hotpot = true, .ice = true};
  REQUIRE(h.count_true() == 2);
  REQUIRE(indulgence_drift(h) == Drift{High, 8.0});
  const Habits no_hotpot{.hotpot = false};
  for (const GivenItem i : {GivenItem::Cuisine, GivenItem::Food, GivenItem::Soup}) {
    REQUIRE(!no_hotpot.rolls_on(i));
  }
  const Habits every{
      .smoking = true,
      .alcoholic = true,
      .drug = true,
      .coffee = true,
      .gluttony = true,
      .sugar = true,
      .salty = true,
      .spicy = true,
      .hotpot = true,
      .ice = true,
      .milk_tea = std::nullopt,
      .cooking = std::nullopt,
      .diet = true,
  };
  REQUIRE(every.count_true() == 10);
}

// `milk_tea` is a habit in full: it counts, it is the key of the item, an explicit `false` rolls a
// give of it, and a diet does not (spec 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-
// design.md §3).
TEST_CASE("needs::milk_tea_is_a_habit") {
  const Habits h{.milk_tea = true};
  REQUIRE(h.count_true() == 1);
  REQUIRE(h.uses(GivenItem::MilkTea) == true);
  REQUIRE(Habits{}.uses(GivenItem::MilkTea) == std::nullopt);
  const Habits no_milk_tea{.milk_tea = false};
  REQUIRE(no_milk_tea.rolls_on(GivenItem::MilkTea));
  REQUIRE(!no_milk_tea.rolls_on(GivenItem::SoftDrink));
  REQUIRE(!h.rolls_on(GivenItem::MilkTea));
  const Habits dieting{.diet = true};
  REQUIRE(!dieting.rolls_on(GivenItem::MilkTea));
  // It moves her needs as a soft drink does: not at all.
  for (const Needs& base : {all(Low), all(Mid), all(High)}) {
    REQUIRE(after_give(base, std::nullopt, GivenItem::MilkTea) == std::nullopt);
    REQUIRE(after_give(base, std::nullopt, GivenItem::MilkTea) ==
            after_give(base, std::nullopt, GivenItem::SoftDrink));
  }
  const Habits every{
      .smoking = true,
      .alcoholic = true,
      .drug = true,
      .coffee = true,
      .gluttony = true,
      .sugar = true,
      .salty = true,
      .spicy = true,
      .hotpot = true,
      .ice = true,
      .milk_tea = true,
      .cooking = std::nullopt,
      .diet = true,
  };
  REQUIRE(every.count_true() == 11);
}

// `cooking` is a habit of no item: it counts toward the drift, and no give is the key's (spec
// 2026-12-08-card-v1-6-cooking-treats-and-meal-invitations-design.md §2).
TEST_CASE("needs::cooking_is_a_habit_of_no_item") {
  const Habits h{.cooking = true};
  REQUIRE(h.count_true() == 1);
  const Habits no_cooking{.cooking = false};
  for (const GivenItem i : {
           GivenItem::Food,
           GivenItem::Cuisine,
           GivenItem::Soup,
           GivenItem::Dessert,
           GivenItem::IceTreat,
           GivenItem::MilkTea,
           GivenItem::SoftDrink,
           GivenItem::Coffee,
           GivenItem::Alcohol,
       }) {
    REQUIRE(!no_cooking.rolls_on(i));
    REQUIRE(no_cooking.uses(i) == std::nullopt);
  }
}

// `gluttony` is the habit for a dish; plain food has none (spec 2026-11-08 §4).
TEST_CASE("needs::cuisine_is_the_gluttony_habit") {
  const Habits h{.gluttony = false};
  REQUIRE(h.uses(GivenItem::Cuisine) == false);
  REQUIRE(h.uses(GivenItem::Food) == std::nullopt);
}

TEST_CASE("needs::NeedLevel wire string table round-trips") {
  const auto table = std::to_array<std::pair<NeedLevel, std::string_view>>({
      {Low, "low"},
      {Mid, "mid"},
      {High, "high"},
  });
  for (const auto& [level, wire] : table) {
    REQUIRE(Json(level).get<std::string>() == wire);
    REQUIRE(from_value<NeedLevel>(Json(std::string{wire})) == level);
  }
}

TEST_CASE("needs::NeedLevel rejects an unknown wire string") {
  REQUIRE_THROWS_AS(from_value<NeedLevel>(Json(std::string{"no_such_variant"})), Json::exception);
  REQUIRE_THROWS_AS(from_value<NeedLevel>(Json(1)), Json::exception);
}

TEST_CASE("needs::Needs rejects a missing required field") {
  const Json valid = parse(R"({"social": "low", "emotional": "high"})");
  REQUIRE_NOTHROW(from_value<Needs>(valid));
  for (const char* key : {"social", "emotional"}) {
    Json broken = valid;
    broken.erase(key);
    REQUIRE_THROWS_AS(from_value<Needs>(broken), Json::exception);
  }
  // `#[serde(default)]` fills an absent level, not a null or a mistyped one.
  Json null_outing = valid;
  null_outing["outing"] = Json(nullptr);
  REQUIRE_THROWS_AS(from_value<Needs>(null_outing), Json::exception);
  Json bad_indulgence = valid;
  bad_indulgence["indulgence"] = "no_such_variant";
  REQUIRE_THROWS_AS(from_value<Needs>(bad_indulgence), Json::exception);
  REQUIRE_THROWS_AS(from_value<Needs>(parse("[]")), Json::exception);
}

TEST_CASE("needs::a rating without outing and indulgence reads them as mid") {
  const auto n = from_value<Needs>(parse(R"({"social": "high", "emotional": "low"})"));
  REQUIRE(n == Needs{.social = High, .emotional = Low, .outing = Mid, .indulgence = Mid});
}

TEST_CASE("needs::carried is total over hours that are NaN or infinite") {
  const Needs rated{.social = Low, .emotional = High, .outing = Low, .indulgence = Low};
  REQUIRE(carried(rated, NAN_HOURS, Habits{}) == rated);
  REQUIRE(carried(rated, -INF_HOURS, Habits{}) == rated);
  REQUIRE(carried(rated, INF_HOURS, Habits{}) ==
          Needs{.social = High, .emotional = Mid, .outing = Mid, .indulgence = Mid});
  REQUIRE(next_change(rated, INF_HOURS, Habits{}) == std::nullopt);
  REQUIRE(next_change(rated, NAN_HOURS, Habits{}) == next_change(rated, 0.0, Habits{}));
}

TEST_CASE("needs::Habits starts with every key unset") {
  const Habits h{};
  REQUIRE(h.smoking == std::nullopt);
  REQUIRE(h.alcoholic == std::nullopt);
  REQUIRE(h.drug == std::nullopt);
  REQUIRE(h.coffee == std::nullopt);
  REQUIRE(h.gluttony == std::nullopt);
  REQUIRE(h.sugar == std::nullopt);
  REQUIRE(h.salty == std::nullopt);
  REQUIRE(h.spicy == std::nullopt);
  REQUIRE(h.hotpot == std::nullopt);
  REQUIRE(h.ice == std::nullopt);
  REQUIRE(h.milk_tea == std::nullopt);
  REQUIRE(h.cooking == std::nullopt);
  REQUIRE(h.diet == std::nullopt);
}

TEST_CASE("needs::Habits uses reads the key of each item") {
  const Habits every{
      .smoking = true,
      .alcoholic = true,
      .drug = true,
      .coffee = true,
      .gluttony = true,
      .sugar = true,
      .salty = false,
      .spicy = false,
      .hotpot = false,
      .ice = true,
      .milk_tea = true,
      .cooking = false,
      .diet = false,
  };
  using enum GivenItem;
  REQUIRE(every.uses(Cigarette) == true);
  REQUIRE(every.uses(Alcohol) == true);
  REQUIRE(every.uses(Herb) == true);
  REQUIRE(every.uses(Coffee) == true);
  REQUIRE(every.uses(Cuisine) == true);
  REQUIRE(every.uses(Dessert) == true);
  REQUIRE(every.uses(IceTreat) == true);
  REQUIRE(every.uses(MilkTea) == true);
  for (const GivenItem i : {Medicine, Food, SoftDrink, Tea, Soup, Watch, Flower, Shoes}) {
    REQUIRE(every.uses(i) == std::nullopt);
  }
}

TEST_CASE("needs::Habits rolls_on_action reads the action's own key or the item it has her take") {
  const Habits no_hotpot{.hotpot = false};
  const Habits no_cooking{.cooking = false};
  const Habits dieting{.diet = true};
  const UserAction hotpot{UserAction::HotpotTogether{}};
  const UserAction cook{UserAction::CookTogether{}};
  REQUIRE(no_hotpot.rolls_on_action(hotpot));
  REQUIRE(dieting.rolls_on_action(hotpot));
  REQUIRE(!Habits{}.rolls_on_action(hotpot));
  REQUIRE(!no_cooking.rolls_on_action(hotpot));
  REQUIRE(no_cooking.rolls_on_action(cook));
  REQUIRE(dieting.rolls_on_action(cook));
  REQUIRE(!Habits{}.rolls_on_action(cook));
  REQUIRE(!no_hotpot.rolls_on_action(cook));
  // Whatever `gluttony` says.
  REQUIRE(Habits{.gluttony = true, .hotpot = false}.rolls_on_action(hotpot));
  REQUIRE(!Habits{.gluttony = false}.rolls_on_action(hotpot));

  // Any other action as a give of what it has her take.
  const Habits no_smoking{.smoking = false};
  REQUIRE(no_smoking.rolls_on_action(UserAction{UserAction::SmokeTogether{}}));
  REQUIRE(no_smoking.rolls_on_action(give(GivenItem::Cigarette)));
  REQUIRE(!no_smoking.rolls_on_action(give(GivenItem::Alcohol)));
  REQUIRE(dieting.rolls_on_action(give(GivenItem::Dessert)));
  REQUIRE(dieting.rolls_on_action(UserAction{UserAction::TreatMeal{}}));
  REQUIRE(!dieting.rolls_on_action(UserAction{UserAction::TreatMilkTea{}}));
  const Habits no_milk_tea{.milk_tea = false};
  REQUIRE(no_milk_tea.rolls_on_action(UserAction{UserAction::AskTreatMilkTea{}}));

  // An action that hands her nothing never rolls.
  REQUIRE(!dieting.rolls_on_action(UserAction{UserAction::Kiss{}}));
  REQUIRE(!dieting.rolls_on_action(UserAction::sex_together()));
  REQUIRE(!no_smoking.rolls_on_action(UserAction{UserAction::WalkTogether{}}));
}

TEST_CASE("needs::give_move says how far each item moves social and indulgence") {
  using enum GivenItem;
  for (const GivenItem item : {Cigarette, Alcohol, Herb, Cuisine, Dessert, IceTreat}) {
    REQUIRE(give_move(item) == Moves{1, 1});
  }
  for (const GivenItem item : {Medicine, Coffee}) {
    REQUIRE(give_move(item) == Moves{-1, -1});
  }
  for (const GivenItem item : {Food, SoftDrink, Tea, Soup, MilkTea, Watch, Gem, Flower, Shoes}) {
    REQUIRE(give_move(item) == std::nullopt);
  }
}

TEST_CASE("needs::indulgence_drift settles by the number of habits that are true") {
  REQUIRE(indulgence_drift(Habits{}) == Drift{Mid, 8.0});
  REQUIRE(indulgence_drift(habits(1)) == Drift{High, 12.0});
  REQUIRE(indulgence_drift(habits(2)) == Drift{High, 8.0});
  REQUIRE(indulgence_drift(habits(3)) == Drift{High, 4.0});
  REQUIRE(indulgence_drift(habits(5)) == Drift{High, 4.0});
}

TEST_CASE("needs::Needs reads serde's positional array, its last two levels optional") {
  REQUIRE(round_trip<Needs>(R"(["low","high"])") ==
          R"({"social":"low","emotional":"high","outing":"mid","indulgence":"mid"})");
  REQUIRE(round_trip<Needs>(R"(["low","high","low"])") ==
          R"({"social":"low","emotional":"high","outing":"low","indulgence":"mid"})");
  REQUIRE(round_trip<Needs>(R"(["low","high","low","high"])") ==
          R"({"social":"low","emotional":"high","outing":"low","indulgence":"high"})");
  REQUIRE_THROWS_AS(from_value<Needs>(parse(R"(["low"])")), Json::exception);
  REQUIRE_THROWS_AS(from_value<Needs>(parse(R"(["low","high","low","high","mid"])")),
                    Json::exception);
  REQUIRE_THROWS_AS(from_value<Needs>(parse(R"(["low","high",null])")), Json::exception);
}
