// SPDX-License-Identifier: MIT
#include "eros/core/effects.hpp"
#include "eros/core/json.hpp"
#include "eros/core/types_fwd.hpp"
#include "support/sorted_dump.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace eros::core;

namespace {

using enum EffectPhase;

using Prior = std::vector<std::optional<UserAction>>;

std::optional<UserAction> give(GivenItem item, std::uint8_t quantity) {
  return UserAction{UserAction::Give{.item = item, .name = std::nullopt, .quantity = quantity}};
}

Json parse(std::string_view text) { return Json::parse(text); }

template <class T> T from_value(const Json& value) { return value.get<T>(); }

// The bytes serde_json prints for `text` read as a `T`.
template <class T> std::string round_trip(std::string_view text) {
  return Json(from_value<T>(parse(text))).dump();
}

bool same(std::span<const std::uint8_t> row, const std::vector<std::uint8_t>& levels) {
  return std::ranges::equal(row, levels);
}

// One cell of the table: the levels of a row and the direction of each step.
struct Cell {
  std::vector<std::uint8_t> levels;
  std::vector<EffectPhase> phases;
};

Cell cell(std::initializer_list<std::uint8_t> levels, std::initializer_list<EffectPhase> phases) {
  return Cell{.levels = levels, .phases = phases};
}

struct TableRow {
  GivenItem item;
  std::vector<Cell> rows;
};

// The spec's §4.1 rows for quantities 1-5 and above 5, with the §4.2 direction of every step.
std::vector<TableRow> table() {
  return {
      TableRow{
          .item = GivenItem::Cigarette,
          .rows =
              {
                  cell({3}, {Peak}),
                  cell({3, 1}, {Peak, Fading}),
                  cell({3, 2, 1}, {Peak, Fading, Fading}),
                  cell({3, 2, 2, 1}, {Peak, Fading, Fading, Fading}),
                  cell({3, 3, 2, 2, 1}, {Peak, Peak, Fading, Fading, Fading}),
                  cell({4, 3, 3, 2, 1}, {Peak, Fading, Fading, Fading, Fading}),
              },
      },
      TableRow{
          .item = GivenItem::Alcohol,
          .rows =
              {
                  cell({1}, {Peak}),
                  cell({1, 3}, {Rising, Peak}),
                  cell({1, 2, 3}, {Rising, Rising, Peak}),
                  cell({1, 2, 2, 3}, {Rising, Rising, Rising, Peak}),
                  cell({1, 2, 2, 3, 3}, {Rising, Rising, Rising, Peak, Peak}),
                  cell({1, 2, 3, 4, 4}, {Rising, Rising, Rising, Peak, Peak}),
              },
      },
      TableRow{
          .item = GivenItem::Medicine,
          .rows =
              {
                  cell({3}, {Peak}),
                  cell({3, 3}, {Peak, Peak}),
                  cell({1, 3, 1}, {Rising, Peak, Fading}),
                  cell({1, 3, 3, 1}, {Rising, Peak, Peak, Fading}),
                  cell({1, 2, 3, 2, 1}, {Rising, Rising, Peak, Fading, Fading}),
                  cell({1, 3, 4, 2, 1}, {Rising, Rising, Peak, Fading, Fading}),
              },
      },
  };
}

// Every quantity the tests sweep: 0 to 7, and 99.
std::vector<std::uint8_t> quantities() { return {0, 1, 2, 3, 4, 5, 6, 7, 99}; }

// Every valuable (spec 2026-10-13-give-categories-design.md §2).
constexpr std::array<GivenItem, 29> VALUABLES{
    GivenItem::Watch,      GivenItem::Gem,       GivenItem::Gold,
    GivenItem::Camera,     GivenItem::Cash,      GivenItem::Antique,
    GivenItem::Artwork,    GivenItem::Handmade,  GivenItem::CreditCard,
    GivenItem::Flower,     GivenItem::Jewelry,   GivenItem::Car,
    GivenItem::Motorcycle, GivenItem::Boat,      GivenItem::Horse,
    GivenItem::Bicycle,    GivenItem::SportsCar, GivenItem::OffRoadVehicle,
    GivenItem::Truck,      GivenItem::Necklace,  GivenItem::Handbag,
    GivenItem::Book,       GivenItem::Knife,     GivenItem::Gun,
    GivenItem::Instrument, GivenItem::Cassette,  GivenItem::Cd,
    GivenItem::Vinyl,      GivenItem::Shoes,
};

} // namespace

// Spec 2026-11-23-twelve-together-actions-and-propose-design.md §5.
TEST_CASE("effects::a_habit_action_lingers_as_one_of_its_item") {
  const auto habit_actions = std::to_array<std::pair<UserAction, GivenItem>>({
      {UserAction{UserAction::SmokeTogether{}}, GivenItem::Cigarette},
      {UserAction{UserAction::SmokeWeedTogether{}}, GivenItem::Herb},
      {UserAction{UserAction::DrinkTogether{}}, GivenItem::Alcohol},
      // Spec 2026-12-08-card-v1-6-cooking-treats-and-meal-invitations-design.md §3.1, §3.3.
      {UserAction{UserAction::TreatMeal{}}, GivenItem::Cuisine},
      {UserAction{UserAction::AskTreatMeal{}}, GivenItem::Cuisine},
      {UserAction{UserAction::CookTogether{}}, GivenItem::Cuisine},
      // Spec 2026-12-09-world-classes-six-together-actions-leaf-makeup-thunder-design.md §4.2.
      {UserAction{UserAction::BbqTogether{}}, GivenItem::Cuisine},
      // Spec 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-
      // design.md §4.
      {UserAction{UserAction::SeafoodTogether{}}, GivenItem::Cuisine},
      {UserAction{UserAction::TreatMilkTea{}}, GivenItem::MilkTea},
      {UserAction{UserAction::AskTreatMilkTea{}}, GivenItem::MilkTea},
  });
  for (const auto& [a, item] : habit_actions) {
    const auto got = active_effects(Prior{a});
    REQUIRE(got.size() == 1);
    REQUIRE(got == active_effects(Prior{give(item, 1)}));
    REQUIRE(got[0].item == item);
    REQUIRE(got[0].quantity == 1);
    REQUIRE(got[0].name == std::nullopt);
  }
  for (const UserAction& a : {
           UserAction{UserAction::WalkTogether{}},
           UserAction::sex_together(),
           UserAction{UserAction::FallAsleepTogether{}},
           UserAction{UserAction::Propose{}},
       }) {
    REQUIRE(active_effects(Prior{a}).empty());
  }
}

TEST_CASE("effects::curve_rows_match_the_spec_table") {
  for (const auto& [item, rows] : table()) {
    for (std::uint8_t q = 1; q <= 5; ++q) {
      REQUIRE(same(curve(item, q), rows[q - 1U].levels));
    }
    for (const std::uint8_t q : {6, 7, 99}) {
      REQUIRE(same(curve(item, q), rows[5].levels));
    }
    REQUIRE(curve(item, 0).empty());
  }
}

// Every step of every row through the public fold: the give sits k turns back and comes out on
// step k with that cell's level and direction.
TEST_CASE("effects::every_step_of_every_row") {
  for (const auto& [item, rows] : table()) {
    for (std::size_t qi = 0; qi < rows.size(); ++qi) {
      const auto& [levels, phases] = rows[qi];
      const auto quantity = static_cast<std::uint8_t>(qi == 5 ? 6 : qi + 1);
      for (std::size_t k = 1; k <= levels.size(); ++k) {
        Prior prior(k - 1);
        prior.push_back(give(item, quantity));
        const auto got = active_effects(prior);
        REQUIRE(got.size() == 1);
        const ActiveEffect& e = got[0];
        REQUIRE(e.level == levels[k - 1]);
        REQUIRE(e.phase == phases[k - 1]);
        REQUIRE(e.step == k);
        REQUIRE(e.steps == levels.size());
      }
    }
  }
}

TEST_CASE("effects::an_effect_ends_after_its_last_step") {
  Prior prior{std::nullopt, std::nullopt};
  prior.push_back(give(GivenItem::Alcohol, 3));
  // k = N is active
  REQUIRE(active_effects(prior).size() == 1);
  prior.insert(prior.begin(), std::nullopt);
  // k = N + 1 is not
  REQUIRE(active_effects(prior).empty());
}

TEST_CASE("effects::a_quantity_above_five_lasts_five_turns") {
  Prior prior(4);
  prior.push_back(give(GivenItem::Medicine, 12));
  const auto got = active_effects(prior);
  const ActiveEffect& e = got.at(0);
  REQUIRE(e.level == 1);
  REQUIRE(e.phase == Fading);
  REQUIRE(e.step == 5);
  REQUIRE(e.steps == 5);
  prior.insert(prior.begin(), std::nullopt);
  REQUIRE(active_effects(prior).empty());
}

TEST_CASE("effects::non_give_entries_and_quantity_zero_are_skipped") {
  const Prior prior{
      UserAction{UserAction::Kiss{}},
      give(GivenItem::Cigarette, 0),
      std::nullopt,
      give(GivenItem::Cigarette, 5),
  };
  const auto got = active_effects(prior);
  REQUIRE(got.size() == 1);
  REQUIRE(got[0].step == 4);
  REQUIRE(got[0].level == 2);
}

TEST_CASE("effects::several_effects_come_newest_first_and_keep_the_name") {
  const UserAction::Give whisky{
      .item = GivenItem::Alcohol,
      .name = "威士忌",
      .quantity = 3,
  };
  const UserAction named{whisky};
  const Prior prior{
      give(GivenItem::Cigarette, 1),
      named,
  };
  const auto got = active_effects(prior);
  REQUIRE(got.size() == 2);
  REQUIRE(got[0].item == GivenItem::Cigarette);
  REQUIRE(got[0].step == 1);
  REQUIRE(got[1].item == GivenItem::Alcohol);
  REQUIRE(got[1].step == 2);
  REQUIRE(got[1].name == std::optional<std::string>{"威士忌"});
}

TEST_CASE("effects::active_effect_serde_shape") {
  const ActiveEffect e{
      .item = GivenItem::Alcohol,
      .name = "威士忌",
      .quantity = 3,
      .level = 2,
      .phase = Rising,
      .step = 2,
      .steps = 3,
  };
  const Json v = Json(e);
  REQUIRE(sorted_dump(v) ==
          sorted_dump(parse(R"({"item": "alcohol", "name": "威士忌", "quantity": 3,
                               "level": 2, "phase": "rising", "step": 2, "steps": 3})")));
  REQUIRE(from_value<ActiveEffect>(v) == e);
  ActiveEffect unnamed = e;
  unnamed.name = std::nullopt;
  REQUIRE(!Json(unnamed).contains("name"));
}

// Each new consumable takes the rows of the existing item that has its shape; those rows are
// pinned by `curve_rows_match_the_spec_table`.
TEST_CASE("effects::new_consumables_follow_their_shape") {
  const auto pairs = std::to_array<std::pair<GivenItem, GivenItem>>({
      {GivenItem::Food, GivenItem::Cigarette},
      {GivenItem::SoftDrink, GivenItem::Cigarette},
      {GivenItem::Tea, GivenItem::Cigarette},
      {GivenItem::Coffee, GivenItem::Medicine},
      {GivenItem::Herb, GivenItem::Medicine},
      {GivenItem::Cuisine, GivenItem::Cigarette},
      {GivenItem::Dessert, GivenItem::Cigarette},
      {GivenItem::Soup, GivenItem::Cigarette},
      {GivenItem::IceTreat, GivenItem::Dessert},
  });
  for (const auto& [item, like] : pairs) {
    for (const std::uint8_t q : quantities()) {
      REQUIRE(std::ranges::equal(curve(item, q), curve(like, q)));
    }
  }
}

// Milk tea lingers as a soft drink does, on its curve (spec
// 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §3).
TEST_CASE("effects::milk_tea_lingers_as_a_soft_drink") {
  for (const std::uint8_t q : quantities()) {
    REQUIRE(std::ranges::equal(curve(GivenItem::MilkTea, q), curve(GivenItem::SoftDrink, q)));
  }
  for (std::uint8_t q = 1; q <= 3; ++q) {
    REQUIRE(!curve(GivenItem::MilkTea, q).empty());
  }
}

// A valuable is an item with no curve; a consumable is not (spec
// 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §2.3).
TEST_CASE("effects::a_valuable_is_an_item_with_no_curve") {
  REQUIRE(is_valuable(GivenItem::Car));
  REQUIRE(is_valuable(GivenItem::Book));
  REQUIRE(is_valuable(GivenItem::Knife));
  REQUIRE(is_valuable(GivenItem::Gun));
  // Spec 2026-12-10-one-pass-over-the-worlds-the-nature-class-world-rules-four-give-items-and-two-
  // life-events-design.md §6: no curve at any quantity.
  for (const GivenItem item : {
           GivenItem::Instrument,
           GivenItem::Cassette,
           GivenItem::Cd,
           GivenItem::Vinyl,
           GivenItem::Shoes,
       }) {
    REQUIRE(is_valuable(item));
    for (const std::uint8_t q : quantities()) {
      REQUIRE(curve(item, q).empty());
    }
  }
  REQUIRE(!is_valuable(GivenItem::MilkTea));
  REQUIRE(!is_valuable(GivenItem::Coffee));
  for (const GivenItem item : VALUABLES) {
    REQUIRE(is_valuable(item));
  }
  for (const GivenItem item : {
           GivenItem::Cigarette,
           GivenItem::Alcohol,
           GivenItem::Food,
           GivenItem::IceTreat,
           GivenItem::Soup,
       }) {
    REQUIRE(!is_valuable(item));
  }
}

TEST_CASE("effects::valuables_never_linger") {
  for (const GivenItem item : VALUABLES) {
    for (const std::uint8_t q : quantities()) {
      REQUIRE(curve(item, q).empty());
    }
    REQUIRE(active_effects(Prior{give(item, 3)}).empty());
  }
}

TEST_CASE("effects::an_accepted_valuable_leaves_the_effects_around_it_alone") {
  const Prior prior{
      give(GivenItem::Coffee, 2),
      give(GivenItem::Watch, 1),
      give(GivenItem::Food, 3),
  };
  const auto got = active_effects(prior);
  REQUIRE(got.size() == 2);
  // coffee x2 is middle [3, 3]: step 1 -> level 3.
  REQUIRE(got[0].item == GivenItem::Coffee);
  REQUIRE(got[0].step == 1);
  REQUIRE(got[0].level == 3);
  // food x3 is front [3, 2, 1]: step 3 -> level 1.
  REQUIRE(got[1].item == GivenItem::Food);
  REQUIRE(got[1].step == 3);
  REQUIRE(got[1].level == 1);
}

TEST_CASE("effects::a_two_word_item_keeps_its_snake_case_in_the_effect") {
  const ActiveEffect e{
      .item = GivenItem::SoftDrink,
      .name = std::nullopt,
      .quantity = 1,
      .level = 3,
      .phase = Peak,
      .step = 1,
      .steps = 1,
  };
  const Json v = Json(e);
  REQUIRE(v["item"] == "soft_drink");
  REQUIRE(from_value<ActiveEffect>(v) == e);
}

TEST_CASE("effects::EffectPhase wire string table round-trips") {
  const auto table = std::to_array<std::pair<EffectPhase, std::string_view>>({
      {Rising, "rising"},
      {Peak, "peak"},
      {Fading, "fading"},
  });
  for (const auto& [phase, wire] : table) {
    REQUIRE(Json(phase).get<std::string>() == wire);
    REQUIRE(from_value<EffectPhase>(Json(std::string{wire})) == phase);
  }
}

TEST_CASE("effects::EffectPhase rejects an unknown wire string") {
  REQUIRE_THROWS_AS(from_value<EffectPhase>(Json(std::string{"no_such_variant"})), Json::exception);
  REQUIRE_THROWS_AS(from_value<EffectPhase>(Json(2)), Json::exception);
}

TEST_CASE("effects::ActiveEffect rejects a missing required field") {
  const Json valid = parse(R"({"item": "food", "quantity": 2, "level": 3, "phase": "peak",
                               "step": 1, "steps": 2})");
  const auto e = from_value<ActiveEffect>(valid);
  REQUIRE(e.name == std::nullopt);
  for (const char* key : {"item", "quantity", "level", "phase", "step", "steps"}) {
    Json broken = valid;
    broken.erase(key);
    REQUIRE_THROWS_AS(from_value<ActiveEffect>(broken), Json::exception);
  }
  Json null_name = valid;
  null_name["name"] = Json(nullptr);
  REQUIRE(from_value<ActiveEffect>(null_name).name == std::nullopt);
  Json bad_name = valid;
  bad_name["name"] = 4;
  REQUIRE_THROWS_AS(from_value<ActiveEffect>(bad_name), Json::exception);
}

TEST_CASE("effects::ActiveEffect rejects a number outside u8 and a float for an integer") {
  const Json valid = parse(R"({"item": "food", "quantity": 2, "level": 3, "phase": "peak",
                               "step": 1, "steps": 2})");
  for (const char* key : {"quantity", "level", "step", "steps"}) {
    Json too_big = valid;
    too_big[key] = 256;
    REQUIRE_THROWS_AS(from_value<ActiveEffect>(too_big), Json::exception);
    Json negative = valid;
    negative[key] = -1;
    REQUIRE_THROWS_AS(from_value<ActiveEffect>(negative), Json::exception);
    Json fractional = valid;
    fractional[key] = 1.5;
    REQUIRE_THROWS_AS(from_value<ActiveEffect>(fractional), Json::exception);
  }
  Json edge = valid;
  edge["quantity"] = 255;
  REQUIRE(from_value<ActiveEffect>(edge).quantity == 255);
}

TEST_CASE("effects::MAX_STEPS caps the curve rows") {
  REQUIRE(MAX_STEPS == 5);
  for (const GivenItem item : {GivenItem::Cigarette, GivenItem::Alcohol, GivenItem::Medicine}) {
    for (const std::uint8_t q : quantities()) {
      REQUIRE(curve(item, q).size() <= MAX_STEPS);
    }
  }
}

TEST_CASE("effects::a give past the end of its row, or one not yet reached, is not active") {
  // Cigarette x1 lasts one turn: it is active only when it is the newest entry.
  REQUIRE(active_effects(Prior{give(GivenItem::Cigarette, 1)}).size() == 1);
  REQUIRE(active_effects(Prior{std::nullopt, give(GivenItem::Cigarette, 1)}).empty());
  REQUIRE(active_effects(Prior{}).empty());
  REQUIRE(active_effects(Prior{std::nullopt, std::nullopt}).empty());
}

TEST_CASE("effects::ActiveEffect reads serde's positional array, the name in second place") {
  REQUIRE(round_trip<ActiveEffect>(R"(["food","x",2,1,"rising",1,2])") ==
          R"({"item":"food","name":"x","quantity":2,"level":1,"phase":"rising","step":1,)"
          R"("steps":2})");
  REQUIRE(round_trip<ActiveEffect>(R"(["food",null,2,1,"rising",1,2])") ==
          R"({"item":"food","quantity":2,"level":1,"phase":"rising","step":1,"steps":2})");
  // The `default` on `name` does not let the array skip it.
  const auto rejected = std::to_array<std::string_view>({
      R"(["food",2,1,"rising",1,2])",
      R"(["food","x",2,1,"rising",1])",
      R"(["food","x",2,1,"rising",1,2,0])",
  });
  for (const std::string_view text : rejected) {
    REQUIRE_THROWS_AS(from_value<ActiveEffect>(parse(text)), Json::exception);
  }
}

TEST_CASE("effects::ActiveEffect reads a unit variant from null alone") {
  // `{"v": {}}` is a unit variant only inside a UserAction's buffered fields.
  REQUIRE_THROWS_AS(from_value<ActiveEffect>(parse(R"({"item":{"food":{}},"quantity":2,"level":1,)"
                                                   R"("phase":"rising","step":1,"steps":2})")),
                    Json::exception);
  REQUIRE_THROWS_AS(from_value<ActiveEffect>(parse(R"(["food",null,2,1,{"rising":{}},1,2])")),
                    Json::exception);
  REQUIRE(round_trip<ActiveEffect>(R"(["food",null,2,1,{"rising":null},1,2])") ==
          R"({"item":"food","quantity":2,"level":1,"phase":"rising","step":1,"steps":2})");
}
