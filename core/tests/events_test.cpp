// SPDX-License-Identifier: MIT
#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"

#include "events_internal.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

using namespace eros::core;

namespace {

using enum EventKind;

// Spec 2026-11-16-prune-life-events-design.md §4.1.
constexpr auto DELETED = std::to_array<std::string_view>({
    "grocery_shopping",
    "in_class",
    "watching_stocks",
    "trading",
    "bumped_someone",
    "weather_change",
    "watching_match",
});

// Spec 2026-12-04-conflict-events-by-target-design.md §4.2.
constexpr auto REPLACED = std::to_array<std::string_view>({
    "quarrel",
    "scolded_superior",
    "hit_someone",
    "got_hit",
});

// `EventKind::ALL.into_iter().chain(EventKind::SPECIAL)`.
std::vector<EventKind> every() {
  std::vector<EventKind> kinds(EventKind_ALL.begin(), EventKind_ALL.end());
  kinds.insert(kinds.end(), EventKind_SPECIAL.begin(), EventKind_SPECIAL.end());
  return kinds;
}

// `v.sort_by_key(|k| k.as_str())`.
std::vector<EventKind> sorted_by_name(std::vector<EventKind> kinds) {
  std::ranges::sort(kinds, {}, [](EventKind k) { return as_str(k); });
  return kinds;
}

// `a.into_iter().chain(b)...`.
template <class... Ranges> std::vector<EventKind> chain(const Ranges&... ranges) {
  std::vector<EventKind> kinds;
  (kinds.insert(kinds.end(), std::ranges::begin(ranges), std::ranges::end(ranges)), ...);
  return kinds;
}

// The conflict kinds by family (spec 2026-12-04-conflict-events-by-target-design.md §4.1).
constexpr std::array<EventKind, 4> WANT_QUARREL{
    WantQuarrel,
    WantQuarrelStranger,
    WantQuarrelSuperior,
    WantQuarrelClient,
};
constexpr std::array<EventKind, 3> SCOLDED_BY{
    ScoldedByStranger,
    ScoldedBySuperior,
    ScoldedByClient,
};
constexpr std::array<EventKind, 3> HIT{HitStranger, HitSuperior, HitClient};
constexpr std::array<EventKind, 3> GOT_HIT_BY{
    GotHitByStranger,
    GotHitBySuperior,
    GotHitByClient,
};

PersonaTraits female() { return PersonaTraits{.female = true, .period = true}; }

// `Worlds::of(&[...])`: a span does not take a braced list before C++26.
Worlds worlds_of(std::initializer_list<Setting> settings) {
  return Worlds::of(std::span<const Setting>(settings.begin(), settings.size()));
}

// `worlds.members()`.
std::vector<Setting> members_of(const Worlds& worlds) {
  const std::span<const Setting> members = worlds.members();
  return {members.begin(), members.end()};
}

// Spec 2026-12-09-card-v1-6-1-design.md §7.3, row for row: `x` fits, `.` does not. Columns, in
// `FIT_COLUMNS` order.
constexpr auto FIT_TABLE = std::to_array<std::pair<EventKind, std::string_view>>({
    {PoliceEncounter, "x.xxx....x......x.xxx.x."},
    {Showering, "x.xxx....x.xxx.xxxxxx.x."},
    {TakingSelfie, "x..xx...........xxx.x.x."},
    {Gaming, "x..xx...........xxx.x.x."},
    {WatchingShow, "x.xxxxxxxxxxxx.xxxxxx.x."},
    {BusinessTrip, "x.xxx..xxx.xxx..xxxxx.x."},
    {Hospitalized, "x.x.x....x......xxxxx.x."},
    {PostSurgery, "x.x.x....x......xxxxx.x."},
    {TempWork, "x.xxx..xxx.xxx..xxxxx.x."},
    {WantToQuitJob, "x.xxx..xxx.xxx..x.xxx.x."},
    {OnACruise, "x.x.x....x......xxxxx.x."},
    {OnABus, "x...x...........xxxxx.x."},
    {OnATaxi, "x...x...........xxxxx.x."},
    {OnATrain, "x.xxx....x......xxxxx.x."},
    {OnAPlane, "x...............xxxxx.x."},
    {Driving, "xx.xx...........xxxxx.x."},
    {SawBag, "x.x.x..xxxxxxx..x.xxx.x."},
    {SawClothes, "x.x.x..xxxxxxx..x.xx..x."},
    {OutShopping, "x.x.x..xxxxxxx..x.xxx.x."},
    {AdmiringArt, "x.x.x..xxx.xxx..xxxxx.x."},
    {CyclingTogether, "xxx.x....x......xxxxx.x."},
    {DiscoTogether, "x..xx...........xxx.x.x."},
    {HouseViewingTogether, "x.x.x..xxx.xxx..x.xxx.x."},
    {OnHighSpeedRailTogether, "x..xx...........xxx.x.x."},
    {OnTheRoad, ".x..xxxxx.xxxxxx..x..x.x"},
    {OnACarriage, "..x..xxxxxxxxx.x..x..x.x"},
    {FightingTogether, "xx.xxxxxx.xxxxxxx.xx.x.x"},
    // Spec 2026-12-09-world-classes-six-together-actions-leaf-makeup-thunder-design.md §4.3.
    {CarBuyingTogether, "xxxxx....x......x.xxx.x."},
});

constexpr std::array<Setting, 24> FIT_COLUMNS{
    Setting::Cyberpunk,      Setting::Wasteland,
    Setting::Steampunk,      Setting::Digital,
    Setting::MonsterTrainer, Setting::Ancient,
    Setting::Medieval,       Setting::Renaissance,
    Setting::AgeOfDiscovery, Setting::IndustrialRevolution,
    Setting::Mmorpg,         Setting::AncientRome,
    Setting::AncientGreece,  Setting::AncientEgypt,
    Setting::Paleolithic,    Setting::Shang,
    Setting::Space,          Setting::CommunistUtopia,
    Setting::Dream,          Setting::WartimeSpy,
    Setting::Unclothed,      Setting::BattleMaidens,
    Setting::Modern,         Setting::Fantasy,
};

// The kinds of `FIT_TABLE` that fit `setting`.
std::vector<EventKind> bound_kinds(Setting setting) {
  std::vector<EventKind> kinds;
  for (const auto& row : FIT_TABLE) {
    if (fits(row.first, setting)) {
      kinds.push_back(row.first);
    }
  }
  return kinds;
}

// Spec 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md
// §6.1, world for world: the bound kinds each has, in the row order of `FIT_TABLE`; `x` has it,
// `.` does not.
constexpr auto WORLD_ROWS = std::to_array<std::pair<Setting, std::string_view>>({
    {Setting::WizardSchool, ".x..x........x..xxx.....xxx."},
    {Setting::Technocracy, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::Upheaval, "xx..xxxxxxxxxxxxxxxxx.x..x.x"},
    {Setting::Rebuilding, "xx..xxxxxxxxxxxxxxxxx.x....x"},
    {Setting::AlienArrival, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::DawnOfCreation, "........................x.x."},
    {Setting::DrownedWorld, "..........x...............x."},
    {Setting::UncannyPowers, "xxxxxxxxxxxxxxxxxxxxxxxx..xx"},
    {Setting::Artists, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::Philosophers, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::Economists, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::DarkAge, "........................xxx."},
    {Setting::EternalNight, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::EternalDay, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::Frozen, "...............x....x...x.xx"},
    {Setting::Rainforest, "........................x.x."},
    {Setting::Outbreak, "xxxxxxxxxxxxxxxxxxxxxxxx..xx"},
    {Setting::SurvivalCrisis, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::BodyCult, ".x..xx..xx......xxxx..x.xxx."},
    {Setting::LastTrain, "xx..x.xxxx...x............x."},
    {Setting::BoomYears, "xx.xxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::ArabianNights, ".x..xx..xx......xxxx..x.xxx."},
});

// Spec 2026-12-10-one-pass-over-the-worlds-the-nature-class-world-rules-four-give-items-and-two-
// life-events-design.md §3 and §4.2, world for world: the bound kinds each has alone, in the row
// order of `FIT_TABLE`; `x` has it, `.` does not. `steppe`, now of the nature class, and `harmony`;
// then the new places by class (modern, fantasy, scifi, nature) and the new premises, which read
// `modern`'s list.
constexpr auto MORE_WORLD_ROWS = std::to_array<std::pair<Setting, std::string_view>>({
    {Setting::Steppe, "xxxxxxxxxxxxxxxxxxx.x...xx.x"},
    {Setting::Harmony, "....x...................xxx."},
    {Setting::GreatDepression, "xx..xxxxxxxxxxxxxxxxx.x..x.x"},
    {Setting::CrimeCity, "xxxxxxxxxxxxxxxxxxxxxxxx..xx"},
    {Setting::BeastfolkTown, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::NinjaVillage, "........................xxx."},
    {Setting::FairyTale, "....x...................xxx."},
    {Setting::Vikings, "........................xxx."},
    {Setting::Vedic, "....x...................xxx."},
    {Setting::Mesopotamia, ".x..xx..xx......xxxx..x.xxx."},
    {Setting::DinosaurAge, "........................x.x."},
    {Setting::Atlantis, ".x..xx..xx......xxxx..x.xx.."},
    {Setting::SlaveFeudal, "....x...................xxx."},
    {Setting::SilkRoad, "....xx..xx......xxxx..x.xxx."},
    {Setting::Mesoamerica, "....x...................xxx."},
    {Setting::LandOfTheDead, "....x...................xxx."},
    {Setting::Atompunk, "xx..xxxxxxx..x..xxxxx.x..x.x"},
    {Setting::DeepSpace, "xxxxxxxxxxxxxxxxxxxxxxxx..xx"},
    {Setting::MechaWar, "xxxxxxxxxxxxxxxxxxxxxxxx..xx"},
    {Setting::Nature, "xxxxxxxxxxxxxxxxxxx.x...xx.x"},
    {Setting::Seaside, "xxxxxxxxxxxxxxxxxxx.x...xx.x"},
    {Setting::RemoteIsland, "xxxxx.xxxxxxx..xxxx.x...x..x"},
    {Setting::WildWest, "xx..xxxxxxx..x..xxx.x...xxxx"},
    {Setting::PoliceState, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::PenguinRule, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::TimeCurrency, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::Drinkers, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::ErosFirst, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::NoUnderwear, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::NoOuterwear, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::LeafClothes, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::NoFirearms, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::AlwaysRaining, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::NoToilets, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    // Spec 2026-12-13-five-accessories-shoes-six-card-keys-two-worlds-windsurf-five-life-events-
    // served-model-and-card-v1-7-3-design.md §7: a premise, and a place with `cyberpunk`'s list.
    {Setting::Undersea, "xxxxxxxxxxxxxxxxxxxxxxxx...x"},
    {Setting::VideoGame, "xxxxxxxxxxxxxxxxxxxxxxxx..xx"},
});

// The twenty-four premises (§3.2; spec 2026-12-12-worlds-into-premises-eight-premises-card-v1-7-2-
// and-event-cue-absence-design.md §5).
constexpr std::array<Setting, 25> PREMISES{
    Setting::Unclothed,      Setting::Technocracy,   Setting::AlienArrival,  Setting::Artists,
    Setting::Philosophers,   Setting::Economists,    Setting::EternalNight,  Setting::EternalDay,
    Setting::SurvivalCrisis, Setting::PoliceState,   Setting::PenguinRule,   Setting::TimeCurrency,
    Setting::Drinkers,       Setting::ErosFirst,     Setting::NoUnderwear,   Setting::NoOuterwear,
    Setting::LeafClothes,    Setting::NoFirearms,    Setting::AlwaysRaining, Setting::Ancient,
    Setting::Nature,         Setting::UncannyPowers, Setting::CrimeCity,     Setting::NoToilets,
    Setting::Undersea,
};

// The premises that bring no list of their own: every premise but the four that were places before
// v3.0.2 (§5.1, §5.3).
constexpr std::array<Setting, 21> LISTLESS{
    Setting::Unclothed,      Setting::Technocracy, Setting::AlienArrival,  Setting::Artists,
    Setting::Philosophers,   Setting::Economists,  Setting::EternalNight,  Setting::EternalDay,
    Setting::SurvivalCrisis, Setting::PoliceState, Setting::PenguinRule,   Setting::TimeCurrency,
    Setting::Drinkers,       Setting::ErosFirst,   Setting::NoUnderwear,   Setting::NoOuterwear,
    Setting::LeafClothes,    Setting::NoFirearms,  Setting::AlwaysRaining, Setting::NoToilets,
    Setting::Undersea,
};

// The four kinds a world without clothes takes with it (§2.2).
constexpr std::array<EventKind, 4> CLOTHES_KINDS{Strip, Streaking, ChangingClothes, SawClothes};

// Spec 2026-11-08-strip-and-world-setting-design.md §4; spec 2026-11-16-prune-life-events-design.md
// §4.3; spec 2026-11-24-focused-tone-four-together-actions-and-user-gender-design.md §4, §6; spec
// 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §5.
constexpr std::array<EventKind, 28> MODERN_ONLY{
    OnATaxi,
    OnACruise,
    OnABus,
    OnATrain,
    OnAPlane,
    Driving,
    PoliceEncounter,
    Showering,
    TakingSelfie,
    Gaming,
    WatchingShow,
    BusinessTrip,
    Hospitalized,
    PostSurgery,
    TempWork,
    SawBag,
    SawClothes,
    OutShopping,
    WantToQuitJob,
    AdmiringArt,
    CyclingTogether,
    DiscoTogether,
    HouseViewingTogether,
    OnHighSpeedRailTogether,
    CarBuyingTogether,
    WatchingTv,
    ListeningToRadio,
    ReadingNewspaper,
};

// Spec 2026-11-19-vehicles-actions-species-design.md §3; spec
// 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §5.
constexpr std::array<EventKind, 3> FANTASY_ONLY{OnTheRoad, OnACarriage, FightingTogether};

template <class T> Json to_value(const T& value) { return Json(value); }

} // namespace

TEST_CASE("events::every_category_holds_its_kinds") {
  const auto count = [](EventCategory c) {
    return static_cast<std::size_t>(
        std::ranges::count_if(EventKind_ALL, [c](EventKind k) { return category(k) == c; }));
  };
  // short, mid, body, trip
  std::array<std::size_t, 4> counts{};
  std::ranges::transform(EventCategory_ALL, counts.begin(), count);
  REQUIRE(counts == std::array<std::size_t, 4>{53, 31, 4, 4});
  REQUIRE(!is_background(EventCategory::Short));
  REQUIRE(!is_background(EventCategory::Mid));
  REQUIRE(is_background(EventCategory::Body));
  REQUIRE(is_background(EventCategory::Trip));
}

TEST_CASE("events::kind_wire_values_round_trip") {
  for (const EventKind k : EventKind_ALL) {
    REQUIRE(to_value(k).get<std::string>() == as_str(k));
    REQUIRE(EventKind_parse(as_str(k)) == k);
  }
  REQUIRE(EventKind_parse("dragon") == std::nullopt);
}

TEST_CASE("events::new_kinds_parse_and_count") {
  const auto cases = std::to_array<std::pair<EventKind, std::string_view>>({
      {SawBag, "saw_bag"},
      {SawClothes, "saw_clothes"},
      {OutShopping, "out_shopping"},
      {BrosGathering, "bros_gathering"},
      {SisGathering, "sis_gathering"},
  });
  for (const auto& [k, s] : cases) {
    REQUIRE(as_str(k) == s);
    REQUIRE(EventKind_parse(s) == k);
    REQUIRE(std::ranges::contains(EventKind_ALL, k));
  }
  REQUIRE(EventKind_ALL.size() == 92);
}

TEST_CASE("events::twenty_five_kinds_speak_emotionally") {
  const auto listed = std::to_array<EventKind>({
      WantQuarrel,
      WantQuarrelStranger,
      WantQuarrelSuperior,
      WantQuarrelClient,
      ScoldedByStranger,
      ScoldedBySuperior,
      ScoldedByClient,
      HitStranger,
      HitSuperior,
      HitClient,
      GotHitByStranger,
      GotHitBySuperior,
      GotHitByClient,
      GotBumped,
      PoliceEncounter,
      ExWantsBack,
      Irritable,
      WantToQuitJob,
      Unwell,
      Sick,
      Period,
      SuddenDesire,
      Drinking,
      SmokingWeed,
      JustHaveSex,
  });
  REQUIRE(listed.size() == 25);
  for (const EventKind k : every()) {
    REQUIRE(speaks_emotionally(k) == std::ranges::contains(listed, k));
  }
}

TEST_CASE("events::seven_more_kinds_parse_and_categorise") {
  const auto cases = std::to_array<std::tuple<EventKind, std::string_view, EventCategory>>({
      {AdmiringScenery, "admiring_scenery", EventCategory::Short},
      {AdmiringArt, "admiring_art", EventCategory::Short},
      {TakingSelfie, "taking_selfie", EventCategory::Short},
      {OnTheRoad, "on_the_road", EventCategory::Mid},
      {WatchingShow, "watching_show", EventCategory::Mid},
      {HavingSex, "having_sex", EventCategory::Mid},
  });
  for (const auto& [k, s, c] : cases) {
    REQUIRE(as_str(k) == s);
    REQUIRE(EventKind_parse(s) == k);
    REQUIRE(category(k) == c);
    REQUIRE(std::ranges::contains(EventKind_ALL, k));
  }
}

TEST_CASE("events::only_a_selfie_and_a_strip_are_photos") {
  for (const EventKind k : EventKind_ALL) {
    REQUIRE(is_photo(k) == (k == TakingSelfie || k == Strip));
  }
}

// Spec 2026-11-26 §6, §7.
TEST_CASE("events::the_two_intimate_lists") {
  REQUIRE(EventKind_ENDS_ON_CHEMISTRY_DROP == std::array<EventKind, 15>{
                                                  ShoweringTogether,
                                                  BathingTogether,
                                                  HavingSexTogether,
                                                  StreakingTogether,
                                                  SkinnyDippingTogether,
                                                  FreeDivingTogether,
                                                  NakedSurfingTogether,
                                                  NakedHorseRidingTogether,
                                                  NakedYogaTogether,
                                                  NakedHikingTogether,
                                                  NakedSkiingTogether,
                                                  NakedHotSpringTogether,
                                                  NakedDancingTogether,
                                                  NakedMassagingTogether,
                                                  NakedCatchingFishTogether,
                                              });
  REQUIRE(EventKind_HOLDS_BACK_INTIMATE_ASKS == std::array<EventKind, 13>{
                                                    BathingTogether,
                                                    ShoweringTogether,
                                                    HotSpringTogether,
                                                    SaunaTogether,
                                                    HavingSexTogether,
                                                    SwimmingTogether,
                                                    ScubaDivingTogether,
                                                    SurfingTogether,
                                                    WindsurfingTogether,
                                                    SkinnyDippingTogether,
                                                    FreeDivingTogether,
                                                    NakedSurfingTogether,
                                                    NakedHotSpringTogether,
                                                });
  // Both are what the group and water properties derive (spec
  // 2026-11-27-together-action-groups-design.md §5.1, §5.2).
  std::vector<EventKind> naked_or_sex;
  std::vector<EventKind> wet_or_sex;
  for (const EventKind k : every()) {
    const std::optional<ActionGroup> group = together_group(k);
    if (group == ActionGroup::Nude || group == ActionGroup::Sex) {
      naked_or_sex.push_back(k);
    }
    if (is_wet(k) || k == HavingSexTogether) {
      wet_or_sex.push_back(k);
    }
  }
  REQUIRE(sorted_by_name({EventKind_ENDS_ON_CHEMISTRY_DROP.begin(),
                          EventKind_ENDS_ON_CHEMISTRY_DROP.end()}) == sorted_by_name(naked_or_sex));
  REQUIRE(sorted_by_name({EventKind_HOLDS_BACK_INTIMATE_ASKS.begin(),
                          EventKind_HOLDS_BACK_INTIMATE_ASKS.end()}) == sorted_by_name(wet_or_sex));
}

// Spec 2026-11-27-together-action-groups-design.md §4.2, §4.3.
TEST_CASE("events::wet_kinds_and_counterparts") {
  std::vector<EventKind> wet;
  for (const EventKind k : every()) {
    if (is_wet(k)) {
      wet.push_back(k);
    }
  }
  REQUIRE(wet == std::vector<EventKind>{
                     BathingTogether,
                     ShoweringTogether,
                     SaunaTogether,
                     HotSpringTogether,
                     SwimmingTogether,
                     ScubaDivingTogether,
                     SurfingTogether,
                     WindsurfingTogether,
                     SkinnyDippingTogether,
                     FreeDivingTogether,
                     NakedSurfingTogether,
                     NakedHotSpringTogether,
                 });
  const auto pairs = std::to_array<std::pair<EventKind, EventKind>>({
      {StreakingTogether, JoggingTogether},
      {NakedHikingTogether, HikingTogether},
      {SkinnyDippingTogether, SwimmingTogether},
      {NakedHotSpringTogether, HotSpringTogether},
      {NakedYogaTogether, YogaTogether},
      {NakedHorseRidingTogether, HorseRidingTogether},
      {NakedDancingTogether, DancingTogether},
      {NakedMassagingTogether, MassagingTogether},
      {FreeDivingTogether, ScubaDivingTogether},
      {NakedSurfingTogether, SurfingTogether},
      {NakedSkiingTogether, SkiingTogether},
      {NakedCatchingFishTogether, CatchingFishTogether},
  });
  const auto counterpart_of = [&pairs](EventKind k) -> std::optional<EventKind> {
    for (const auto& [nude, clothed] : pairs) {
      if (nude == k) {
        return clothed;
      }
    }
    return std::nullopt;
  };
  for (const EventKind k : every()) {
    REQUIRE(clothed_counterpart(k) == counterpart_of(k));
  }
  // spec 2026-11-27-passion-group-design.md §4
  REQUIRE(together_group(HavingSexTogether) == ActionGroup::Sex);
  for (const auto& [nude, clothed] : pairs) {
    REQUIRE(together_group(nude) == ActionGroup::Nude);
    // Scuba, surf and ski are thrill (spec 2026-12-05-fkk-and-thrill-moves-design.md §4); every
    // other clothed counterpart is general.
    const ActionGroup group = (clothed == ScubaDivingTogether || clothed == SurfingTogether ||
                               clothed == WindsurfingTogether || clothed == SkiingTogether)
                                  ? ActionGroup::Thrill
                                  : ActionGroup::General;
    REQUIRE(together_group(clothed) == group);
  }
  for (const EventKind k : {Bathing, Showering, TravelingTogether, OnADate}) {
    REQUIRE(together_group(k) == std::nullopt);
    REQUIRE(!is_wet(k));
  }
}

// Spec 2026-12-05-fkk-and-thrill-moves-design.md §4: five kinds the general group held read as
// thrill; their naturism counterparts stay.
TEST_CASE("events::five_general_kinds_moved_to_thrill") {
  const auto thrill = std::to_array<EventKind>({
      UsingToiletTogether,
      SmokingWeedTogether,
      ScubaDivingTogether,
      SurfingTogether,
      WindsurfingTogether,
      SkiingTogether,
  });
  for (const EventKind k : thrill) {
    REQUIRE(together_group(k) == ActionGroup::Thrill);
  }
  const auto nude = std::to_array<EventKind>({
      FreeDivingTogether,
      NakedSurfingTogether,
      NakedSkiingTogether,
  });
  for (const EventKind k : nude) {
    REQUIRE(together_group(k) == ActionGroup::Nude);
  }
}

TEST_CASE("events::the_shared_kinds_are_the_date_and_everything_done_together") {
  for (const EventKind k : every()) {
    const bool expected = k == OnADate || as_str(k).ends_with("_together");
    REQUIRE(is_shared(k) == expected);
  }
  REQUIRE((is_shared(TravelingTogether) && is_shared(HikingTogether)));
  REQUIRE((!is_shared(TakingSelfie) && !is_shared(ShortTrip)));
}

TEST_CASE("events::the_deleted_kinds_are_gone") {
  for (const std::string_view name : DELETED) {
    REQUIRE(EventKind_parse(name) == std::nullopt);
  }
  REQUIRE(EventKind_ALL.size() == 92);
}

TEST_CASE("events::the_replaced_conflict_kinds_are_gone") {
  for (const std::string_view name : REPLACED) {
    REQUIRE(EventKind_parse(name) == std::nullopt);
  }
}

TEST_CASE("events::slots") {
  for (const EventKind k : {Period, PeriodScare}) {
    REQUIRE(slot(k) == Slot::Cycle);
  }
  for (const EventKind k : {Sick, LongTrip, TravelingTogether}) {
    REQUIRE(slot(k) == Slot::Background);
  }
  for (const EventKind k : {PregnancyScare, Asleep, OnADate}) {
    REQUIRE(slot(k) == Slot::Foreground);
  }
  // The three slots partition every kind, `ALL` and `SPECIAL` alike.
  std::vector<EventKind> parted;
  for (const Slot s : {Slot::Foreground, Slot::Background, Slot::Cycle}) {
    const std::vector<EventKind> in_slot = kinds_in(s);
    parted.insert(parted.end(), in_slot.begin(), in_slot.end());
  }
  REQUIRE(sorted_by_name(every()) == sorted_by_name(parted));
  // A slot other than the cycle still follows the category.
  for (const EventKind k : kinds_in(Slot::Background)) {
    REQUIRE(is_background(k));
  }
  REQUIRE(is_background(Period));
}

TEST_CASE("events::fkk_undresses_by_kind_and_pair") {
  using enum Undress;
  const auto cases = std::to_array<std::tuple<EventKind, bool, std::optional<Undress>>>({
      {JoggingTogether, true, Half},
      {JoggingTogether, false, std::nullopt},
      {WalkingTogether, true, Naked},
      {WalkingTogether, false, Naked},
      {ScubaDivingTogether, true, Half},
      {SurfingTogether, true, Half},
      {SurfingTogether, false, std::nullopt},
      // Windsurfing has no naked counterpart (spec 2026-12-13-five-accessories-shoes-six-card-
      // keys-two-worlds-windsurf-five-life-events-served-model-and-card-v1-7-3-design.md §8).
      {WindsurfingTogether, true, Naked},
      {WindsurfingTogether, false, Naked},
      {CommittingCrimeTogether, false, Naked},
      {UsingToiletTogether, false, Naked},
      {CustomTogether, false, Naked},
      {SkinnyDippingTogether, true, std::nullopt},
      {HavingSexTogether, true, std::nullopt},
      {Reading, true, std::nullopt},
  });
  for (const auto& [kind, compatible, want] : cases) {
    REQUIRE(undressed_by_fkk(kind, true, compatible) == want);
    REQUIRE(undressed_by_fkk(kind, false, compatible) == std::nullopt);
  }
}

TEST_CASE("events::the_naturism_counterparts_are_the_twelve") {
  std::vector<EventKind> have;
  for (const EventKind k : EventKind_SPECIAL) {
    if (has_naturism_counterpart(k)) {
      have.push_back(k);
    }
  }
  REQUIRE(have.size() == 12);
  const auto with_counterpart = std::to_array<EventKind>({
      JoggingTogether,
      HikingTogether,
      SkiingTogether,
      SwimmingTogether,
      ScubaDivingTogether,
      SurfingTogether,
      HotSpringTogether,
      YogaTogether,
      HorseRidingTogether,
      DancingTogether,
      MassagingTogether,
      CatchingFishTogether,
  });
  for (const EventKind k : with_counterpart) {
    REQUIRE(has_naturism_counterpart(k));
  }
  REQUIRE(!has_naturism_counterpart(WindsurfingTogether));
}

TEST_CASE("events::health_parses_its_three_values") {
  REQUIRE(Health_parse("weak") == Health::Weak);
  REQUIRE(Health_parse("normal") == Health::Normal);
  REQUIRE(Health_parse("strong") == Health::Strong);
  REQUIRE(Health_parse("fragile") == std::nullopt);
  REQUIRE(Health_default() == Health::Normal);
}

TEST_CASE("events::offline_follows_the_persona") {
  const PersonaTraits male{};
  const PersonaTraits she = female();
  for (const PersonaTraits* persona : {&male, &she}) {
    for (const EventKind k : {BrosGathering, SisGathering, AwayFromPhone, Busy, InBattle, Asleep}) {
      REQUIRE(is_offline(k, *persona));
    }
    for (const EventKind k : {SawBag, SawClothes, Reading}) {
      REQUIRE(!is_offline(k, *persona));
    }
  }
  REQUIRE(is_offline(OutShopping, she));
  REQUIRE(!is_offline(OutShopping, male));
  const auto offline = std::to_array<EventKind>({
      AwayFromPhone,
      Busy,
      InBattle,
      Asleep,
      OutShopping,
      BrosGathering,
      SisGathering,
      HavingSex,
  });
  for (const EventKind k : EventKind_ALL) {
    REQUIRE(may_be_offline(k) == std::ranges::contains(offline, k));
  }
}

TEST_CASE("events::follow_table_is_what_the_spec_says") {
  const auto table = std::to_array<std::pair<EventKind, EventKind>>({
      {ExMessage, HavingSex},
      {SuddenDesire, HavingSex},
      {Sick, PeriodScare},
      {HavingSex, PregnancyScare},
      {BusinessTrip, OnTheWay},
      {BusinessTrip, Busy},
      {BusinessTrip, TempWork},
      {ShortTrip, OnTheRoad},
      {LongTrip, AdmiringScenery},
      {HometownVisit, TakingSelfie},
      {TravelingTogether, OnTheRoad},
      {TravelingTogether, AdmiringScenery},
      {TravelingTogether, TakingSelfie},
      {HometownVisit, BrosGathering},
      {HometownVisit, SisGathering},
      {Hospitalized, Reading},
      {PostSurgery, Gaming},
      {Period, Irritable},
      {Period, Unwell},
      {Breakup, Irritable},
      {InBattle, Irritable},
      {GotBumped, Unwell},
      {WorkingOut, Showering},
      {WorkingOut, Bathing},
  });
  for (const auto& [prior, kind] : table) {
    REQUIRE(follows(prior, kind));
  }
  // Spec 2026-12-04-conflict-events-by-target-design.md §4.3.
  for (const EventKind k : chain(WANT_QUARREL, SCOLDED_BY)) {
    REQUIRE(follows(k, Irritable));
  }
  for (const EventKind k : GOT_HIT_BY) {
    REQUIRE(follows(k, Unwell));
  }
  for (const EventKind k : {ScoldedBySuperior, ScoldedByClient}) {
    REQUIRE(follows(k, WantToQuitJob));
  }
  for (const EventKind k : WANT_QUARREL) {
    REQUIRE(follows(k, PonderingLife));
  }
  for (const EventKind k : {ScoldedByStranger, HitStranger, HitSuperior, HitClient}) {
    REQUIRE(!follows(k, WantToQuitJob));
    REQUIRE(!follows(k, PonderingLife));
  }
  for (const EventKind k : chain(HIT, GOT_HIT_BY)) {
    REQUIRE(!follows(k, Irritable));
  }
  for (const EventKind k : HIT) {
    REQUIRE(!follows(k, Unwell));
  }
  REQUIRE(!follows(Reading, HavingSex));
  REQUIRE(!follows(HavingSex, HavingSex));
}

// Spec 2026-11-23-twelve-together-actions-and-propose-design.md §6: bed with the user leads to a
// scare as her own sex does, and ends her virginity.
TEST_CASE("events::sex_together_counts_as_sex") {
  REQUIRE(follows(HavingSexTogether, PregnancyScare));
  REQUIRE(!follows(HavingSexTogether, HavingSex));
  REQUIRE(!follows(AsleepTogether, PregnancyScare));
  REQUIRE(EventKind_SEX == std::array<EventKind, 3>{HavingSex, JustHaveSex, HavingSexTogether});
}

// Spec 2026-12-12-worlds-into-premises-eight-premises-card-v1-7-2-and-event-cue-absence-design.md
// §6: five places and eight premises, counted apart, in the card's order.
TEST_CASE("events::five_places_and_eight_premises_are_kept_apart") {
  using enum Setting;
  REQUIRE(members_of(worlds_of({
              Shang,
              Fantasy,
              Medieval,
              Vikings,
              Vedic,
              Renaissance,
              Unclothed,
              Artists,
              Philosophers,
              Economists,
              EternalNight,
              EternalDay,
              PoliceState,
              PenguinRule,
              Drinkers,
              Ancient,
          })) == std::vector<Setting>{
                     Shang,
                     Fantasy,
                     Medieval,
                     Vikings,
                     Vedic,
                     Unclothed,
                     Artists,
                     Philosophers,
                     Economists,
                     EternalNight,
                     EternalDay,
                     PoliceState,
                     PenguinRule,
                 });
  // A sixth place does not push out a later premise.
  Worlds w = worlds_of({Shang, Fantasy, Medieval, Vikings, Vedic, Renaissance, NoFirearms});
  REQUIRE((w.contains(NoFirearms) && !w.contains(Renaissance)));
  // A ninth premise does not push out a later place.
  w = worlds_of({
      Unclothed,
      Artists,
      Philosophers,
      Economists,
      EternalNight,
      EternalDay,
      PoliceState,
      PenguinRule,
      Drinkers,
      Shang,
  });
  REQUIRE((w.contains(Shang) && !w.contains(Drinkers)));
  // Places and premises interleave as the card writes them.
  REQUIRE(members_of(worlds_of({Artists, Shang, Ancient})) ==
          std::vector<Setting>{Artists, Shang, Ancient});
}

// §5.1: with no place among her worlds, `ancient` gives the list, then `nature`, then `modern`; a
// place among them decides alone.
TEST_CASE("events::ancient_then_nature_then_modern_give_the_list_without_a_place") {
  using enum Setting;
  for (const Setting alone : {Ancient, Nature, UncannyPowers, CrimeCity, NoToilets}) {
    for (const EventKind k : WORLD_BOUND) {
      REQUIRE(fits(k, worlds_of({alone})) == fits(k, alone));
    }
  }
  REQUIRE(
      (fits(WatchingShow, Ancient) && !fits(OnAPlane, Ancient) && !fits(TakingSelfie, Ancient)));
  for (const EventKind k : WORLD_BOUND) {
    REQUIRE(fits(k, worlds_of({Ancient, Philosophers})) == fits(k, Ancient));
    REQUIRE(fits(k, worlds_of({Nature, Ancient})) == fits(k, Ancient));
    REQUIRE(fits(k, worlds_of({Nature, Artists})) == fits(k, Nature));
    REQUIRE(fits(k, worlds_of({Shang, Ancient})) == fits(k, Shang));
    REQUIRE(fits(k, worlds_of({Fantasy, Nature})) == fits(k, Fantasy));
  }
  REQUIRE(!fits(OnAPlane, worlds_of({Fantasy, Nature})));
  // The replacement §4.1 names for `savanna` has its list.
  const Worlds savanna = worlds_of({Paleolithic, Nature, NoToilets});
  for (const EventKind k : WORLD_BOUND) {
    REQUIRE(fits(k, savanna) == fits(k, DawnOfCreation));
  }
  REQUIRE(!savanna.has_toilets());
}

// §5.3: `uncanny_powers` and `crime_city` give the fight over any place, and nothing else; a world
// without weapons still takes it away.
TEST_CASE("events::uncanny_powers_and_crime_city_give_the_fight") {
  using enum Setting;
  REQUIRE(!fits(FightingTogether, Modern));
  for (const Setting p : {UncannyPowers, CrimeCity}) {
    REQUIRE(fits(FightingTogether, p));
    REQUIRE(fits(FightingTogether, worlds_of({Modern, p})));
    REQUIRE(fits(FightingTogether, worlds_of({p, Artists})));
    REQUIRE(!fits(FightingTogether, worlds_of({Atlantis, p})));
    for (const EventKind k : WORLD_BOUND) {
      if (k != FightingTogether) {
        REQUIRE(fits(k, worlds_of({Shang, p})) == fits(k, Shang));
      }
    }
  }
}

// Spec 2026-12-12-worlds-into-premises-eight-premises-card-v1-7-2-and-event-cue-absence-design.md
// §5.4: `crime_city`, alone or among her worlds, reads a neutral or absent `risky` as `love` and an
// absent `loves_stealing` as `true`; what the card writes otherwise is kept.
TEST_CASE("events::crime_city_reads_risky_and_loves_stealing") {
  using enum Setting;
  const std::array<Worlds, 3> worlds{
      Worlds(CrimeCity),
      worlds_of({Shang, CrimeCity}),
      worlds_of({CrimeCity, Artists}),
  };
  for (const Worlds& w : worlds) {
    REQUIRE(w.risky(Taste::Neutral) == Taste::Love);
    REQUIRE(w.risky(Taste::Dislike) == Taste::Dislike);
    REQUIRE(w.risky(Taste::Love) == Taste::Love);
    REQUIRE(w.loves_stealing(std::nullopt));
    REQUIRE(w.loves_stealing(true));
    REQUIRE(!w.loves_stealing(false));
  }
  for (const Setting s : Setting_ALL) {
    if (s == CrimeCity) {
      continue;
    }
    REQUIRE(Worlds(s).risky(Taste::Neutral) == Taste::Neutral);
    REQUIRE(!Worlds(s).loves_stealing(std::nullopt));
  }
}

// §5.2: the nature premise over any place carries the class's effects, its steward line once.
TEST_CASE("events::the_nature_premise_lives_off_the_land_over_any_place") {
  using enum Setting;
  REQUIRE(worlds_of({Medieval, Nature}).lives_off_the_land());
  REQUIRE(worlds_of({Medieval, Nature}).clothing_lines().size() == 1);
  REQUIRE(worlds_of({Seaside, Nature, Steppe}).clothing_lines().size() == 1);
  REQUIRE(!worlds_of({Medieval, Ancient}).lives_off_the_land());
}

// Spec 2026-12-12-worlds-into-premises-eight-premises-card-v1-7-2-and-event-cue-absence-design.md
// §4, §5: eighty worlds, six keys gone with no alias, `no_toilets` new, and twenty-four premises.
TEST_CASE("events::six_worlds_are_gone_and_no_toilets_is_new") {
  REQUIRE(Setting_ALL.size() == 82);
  for (const std::string_view gone :
       {"doomsday_eve", "cataclysm", "iron_curtain", "literati", "savanna", "mythology"}) {
    REQUIRE(Setting_parse(gone) == std::nullopt);
  }
  REQUIRE(Setting_parse("no_toilets") == Setting::NoToilets);
  REQUIRE(is_premise(Setting::NoToilets));
  REQUIRE(!has_toilets(Setting::NoToilets));
  REQUIRE(std::ranges::count_if(Setting_ALL, [](Setting s) { return !has_toilets(s); }) == 1);
  REQUIRE(std::ranges::count_if(Setting_ALL, [](Setting s) { return is_premise(s); }) == 25);
  for (const Setting p :
       {Setting::Ancient, Setting::Nature, Setting::UncannyPowers, Setting::CrimeCity}) {
    REQUIRE(is_premise(p));
  }
}

TEST_CASE("events::setting_parses_every_world") {
  REQUIRE(Setting_parse("modern") == Setting::Modern);
  REQUIRE(Setting_parse("fantasy") == Setting::Fantasy);
  REQUIRE(Setting_parse("cyberpunk") == Setting::Cyberpunk);
  REQUIRE(Setting_parse("wasteland") == Setting::Wasteland);
  REQUIRE(Setting_parse("steampunk") == Setting::Steampunk);
  REQUIRE(Setting_parse("digital") == Setting::Digital);
  REQUIRE(Setting_parse("monster_trainer") == Setting::MonsterTrainer);
  REQUIRE(Setting_parse("ancient") == Setting::Ancient);
  REQUIRE(Setting_parse("medieval") == Setting::Medieval);
  REQUIRE(Setting_parse("renaissance") == Setting::Renaissance);
  REQUIRE(Setting_parse("age_of_discovery") == Setting::AgeOfDiscovery);
  REQUIRE(Setting_parse("industrial_revolution") == Setting::IndustrialRevolution);
  const auto words = std::to_array<std::pair<std::string_view, Setting>>({
      {"mmorpg", Setting::Mmorpg},
      {"steppe", Setting::Steppe},
      {"ancient_rome", Setting::AncientRome},
      {"ancient_greece", Setting::AncientGreece},
      {"ancient_egypt", Setting::AncientEgypt},
      {"paleolithic", Setting::Paleolithic},
      {"shang", Setting::Shang},
      {"space", Setting::Space},
      {"communist_utopia", Setting::CommunistUtopia},
      {"dream", Setting::Dream},
      {"wartime_spy", Setting::WartimeSpy},
      {"unclothed", Setting::Unclothed},
      {"battle_maidens", Setting::BattleMaidens},
      {"wizard_school", Setting::WizardSchool},
      {"technocracy", Setting::Technocracy},
      {"upheaval", Setting::Upheaval},
      {"rebuilding", Setting::Rebuilding},
      {"alien_arrival", Setting::AlienArrival},
      {"dawn_of_creation", Setting::DawnOfCreation},
      {"drowned_world", Setting::DrownedWorld},
      {"uncanny_powers", Setting::UncannyPowers},
      {"artists", Setting::Artists},
      {"philosophers", Setting::Philosophers},
      {"economists", Setting::Economists},
      {"dark_age", Setting::DarkAge},
      {"eternal_night", Setting::EternalNight},
      {"eternal_day", Setting::EternalDay},
      {"frozen", Setting::Frozen},
      {"rainforest", Setting::Rainforest},
      {"harmony", Setting::Harmony},
      {"outbreak", Setting::Outbreak},
      {"survival_crisis", Setting::SurvivalCrisis},
      {"body_cult", Setting::BodyCult},
      {"last_train", Setting::LastTrain},
      {"boom_years", Setting::BoomYears},
      {"arabian_nights", Setting::ArabianNights},
      {"great_depression", Setting::GreatDepression},
      {"crime_city", Setting::CrimeCity},
      {"beastfolk_town", Setting::BeastfolkTown},
      {"ninja_village", Setting::NinjaVillage},
      {"fairy_tale", Setting::FairyTale},
      {"vikings", Setting::Vikings},
      {"vedic", Setting::Vedic},
      {"mesopotamia", Setting::Mesopotamia},
      {"dinosaur_age", Setting::DinosaurAge},
      {"atlantis", Setting::Atlantis},
      {"slave_feudal", Setting::SlaveFeudal},
      {"silk_road", Setting::SilkRoad},
      {"mesoamerica", Setting::Mesoamerica},
      {"land_of_the_dead", Setting::LandOfTheDead},
      {"atompunk", Setting::Atompunk},
      {"deep_space", Setting::DeepSpace},
      {"mecha_war", Setting::MechaWar},
      {"nature", Setting::Nature},
      {"seaside", Setting::Seaside},
      {"remote_island", Setting::RemoteIsland},
      {"wild_west", Setting::WildWest},
      {"police_state", Setting::PoliceState},
      {"penguin_rule", Setting::PenguinRule},
      {"time_currency", Setting::TimeCurrency},
      {"drinkers", Setting::Drinkers},
      {"eros_first", Setting::ErosFirst},
      {"no_underwear", Setting::NoUnderwear},
      {"no_outerwear", Setting::NoOuterwear},
      {"leaf_clothes", Setting::LeafClothes},
      {"no_firearms", Setting::NoFirearms},
      {"always_raining", Setting::AlwaysRaining},
      {"no_toilets", Setting::NoToilets},
      {"undersea", Setting::Undersea},
      {"video_game", Setting::VideoGame},
  });
  for (const auto& [word, world] : words) {
    REQUIRE(Setting_parse(word) == world);
    REQUIRE(std::ranges::contains(Setting_ALL, world));
  }
  REQUIRE(Setting_ALL.size() == 82);
  for (std::size_t i = 0; i < Setting_ALL.size(); ++i) {
    REQUIRE(!std::ranges::contains(Setting_ALL.begin(), Setting_ALL.begin() + i, Setting_ALL[i]));
  }
  const auto others = std::to_array<std::string_view>({
      "outer_space",
      "Cyberpunk",
      "steam-punk",
      " digital",
      "monster-trainer",
      "pokemon",
      "Medieval",
      "industrial",
      "maplestory",
      "race_car",
      "rome",
      "egypt",
      "",
  });
  for (const std::string_view other : others) {
    REQUIRE(Setting_parse(other) == std::nullopt);
  }
  REQUIRE(Setting_default() == Setting::Modern);
}

// Spec 2026-12-10-one-pass-over-the-worlds-the-nature-class-world-rules-four-give-items-and-two-
// life-events-design.md §3.3, §3.4: a released key that went is an unknown key, with no alias, and
// so is every world asked for and not added; a card that writes one lives in `modern`.
TEST_CASE("events::a_key_that_went_or_never_came_does_not_parse") {
  const auto went = std::to_array<std::string_view>({
      "hellenistic",
      "racing",
      "high_fantasy",
      "agrarian",
      "uploaded",
      "scientists",
      "harmony_ru",
      "harmony_dao",
      "harmony_fo",
      "card_duelists",
      "anime",
      "cooking_duels",
      "ai_rule",
      "simulation",
      // Spec 2026-12-11-ask-wear-accessory-four-worlds-removed-and-card-v1-7-1-design.md §5.
      "edo",
      "great_leap",
      "late_qing",
      "war_torn",
  });
  REQUIRE(went.size() == 18);
  const auto never_added = std::to_array<std::string_view>({
      "poland",
      "baltic",
      "hawaii",
      "kazakhstan",
      "mongolia",
      "caucasus",
      "berlin",
      "scotland",
      "java",
      "mexico",
      "macau",
      "portugal",
      "interwar_vienna",
      "balkan_powder_keg",
      "victorian_hong_kong",
      "minguo",
      "holy_roman_empire",
      "feudal_wars",
      "babylon",
      "dutch_east_india",
      "pirates",
      "matriarchal_tribe",
      "superheroes",
      "galactic_war",
      "twisted_fairy_tale",
      "manga_artists",
      "mathematics_supreme",
      "alien_visitor",
      "global_village",
      "analog_era",
      "fengshen",
      "iga",
      "aztec",
      "fortress_city",
      "starship_explorers",
      "moon",
      "koga",
      "maya",
      "vedic_india",
      "surveillance_state",
      "doll_land",
      "social_experiment",
      "gatherers",
      "zen",
      "madness",
      "speechless",
      "no_cameras",
      "no_computers",
      "all_women",
      "all_men",
      "everyone_armed",
      "foul_mouthed",
      "sweet_talk",
  });
  const auto check = [](std::string_view key) {
    REQUIRE(Setting_parse(key) == std::nullopt);
    const Json card = std::string{key};
    REQUIRE(Worlds::from_card(&card) == std::nullopt);
    // Beside a world that stayed it is dropped, as any unknown key is.
    const Json beside = Json::array({"shang", std::string{key}});
    REQUIRE(Worlds::from_card(&beside) == std::optional<Worlds>{Worlds(Setting::Shang)});
  };
  for (const std::string_view key : went) {
    check(key);
  }
  for (const std::string_view key : never_added) {
    check(key);
  }
}

TEST_CASE("events::the_fit_table") {
  for (const auto& [kind, row] : FIT_TABLE) {
    REQUIRE(row.size() == FIT_COLUMNS.size());
    for (std::size_t i = 0; i < FIT_COLUMNS.size(); ++i) {
      REQUIRE(fits(kind, FIT_COLUMNS[i]) == (row[i] == 'x'));
    }
  }
}

TEST_CASE("events::the_v1_6_2_worlds_have_their_bound_kinds") {
  for (const auto& [setting, row] : WORLD_ROWS) {
    REQUIRE(row.size() == FIT_TABLE.size());
    for (std::size_t i = 0; i < FIT_TABLE.size(); ++i) {
      REQUIRE(fits(FIT_TABLE[i].first, setting) == (row[i] == 'x'));
    }
  }
  // With the twenty-four of `FIT_COLUMNS` and the thirty-six of `MORE_WORLD_ROWS`, every world
  // there is.
  for (const Setting s : Setting_ALL) {
    const auto has_row = [s](const auto& rows) {
      return std::ranges::any_of(rows, [s](const auto& row) { return row.first == s; });
    };
    REQUIRE(std::ranges::contains(FIT_COLUMNS, s) ==
            !(has_row(WORLD_ROWS) || has_row(MORE_WORLD_ROWS)));
  }
}

// §6.1: the drowned world keeps the cruise alone of its class's base and fights; the train keeps
// what a train can hold, and fights.
TEST_CASE("events::the_drowned_world_and_the_last_train_have_short_lists") {
  REQUIRE(bound_kinds(Setting::DrownedWorld) ==
          std::vector<EventKind>{OnACruise, FightingTogether});
  REQUIRE(bound_kinds(Setting::LastTrain) == std::vector<EventKind>{
                                                 PoliceEncounter,
                                                 Showering,
                                                 WatchingShow,
                                                 Hospitalized,
                                                 PostSurgery,
                                                 TempWork,
                                                 WantToQuitJob,
                                                 OnATrain,
                                                 FightingTogether,
                                             });
}

// §6.1: the worlds whose list is another world's.
TEST_CASE("events::some_v1_6_2_worlds_copy_a_column") {
  using S = Setting;
  const auto copies = std::to_array<std::pair<Setting, Setting>>({
      {S::BodyCult, S::AncientRome},
      {S::ArabianNights, S::AncientRome},
      {S::Frozen, S::Wasteland},
      {S::DawnOfCreation, S::Paleolithic},
      {S::Rainforest, S::Paleolithic},
      {S::Harmony, S::Ancient},
      {S::DarkAge, S::Fantasy},
      {S::Technocracy, S::Modern},
      {S::AlienArrival, S::Modern},
      {S::Artists, S::Modern},
      {S::Philosophers, S::Modern},
      {S::Economists, S::Modern},
      {S::EternalNight, S::Modern},
      {S::EternalDay, S::Modern},
      {S::SurvivalCrisis, S::Modern},
  });
  for (const EventKind k : every()) {
    for (const auto& [copy, source] : copies) {
      REQUIRE(fits(k, copy) == fits(k, source));
    }
  }
}

// §6.2: in `outbreak` an absent `hygienic` reads `true` and what the card writes is kept; every
// other world reads the card as it is.
TEST_CASE("events::outbreak_reads_an_absent_hygienic_as_true") {
  REQUIRE(hygienic(Setting::Outbreak, std::nullopt) == true);
  REQUIRE(hygienic(Setting::Outbreak, true) == true);
  REQUIRE(hygienic(Setting::Outbreak, false) == false);
  for (const Setting s : Setting_ALL) {
    if (s == Setting::Outbreak) {
      continue;
    }
    for (const std::optional<bool> card :
         {std::optional<bool>{}, std::optional{true}, std::optional{false}}) {
      REQUIRE(hygienic(s, card) == card);
    }
  }
}

// §6.2: in `boom_years` `loves_money` reads `true` unless the card writes `false`; every other
// world reads `true` only for a `true`.
TEST_CASE("events::boom_years_reads_loves_money_unless_the_card_says_no") {
  REQUIRE(loves_money(Setting::BoomYears, std::nullopt));
  REQUIRE(loves_money(Setting::BoomYears, true));
  REQUIRE(!loves_money(Setting::BoomYears, false));
  for (const Setting s : Setting_ALL) {
    if (s == Setting::BoomYears) {
      continue;
    }
    REQUIRE(!loves_money(s, std::nullopt));
    REQUIRE(loves_money(s, true));
    REQUIRE(!loves_money(s, false));
  }
}

TEST_CASE("events::the_new_and_the_moved_worlds_have_their_bound_kinds") {
  for (const auto& [setting, row] : MORE_WORLD_ROWS) {
    REQUIRE(row.size() == FIT_TABLE.size());
    for (std::size_t i = 0; i < FIT_TABLE.size(); ++i) {
      const EventKind kind = FIT_TABLE[i].first;
      REQUIRE(fits(kind, setting) == (row[i] == 'x'));
      REQUIRE(fits(kind, worlds_of({setting})) == (row[i] == 'x'));
    }
  }
  REQUIRE(Setting_ALL.size() == 82);
  for (std::size_t i = 0; i < MORE_WORLD_ROWS.size(); ++i) {
    for (std::size_t j = 0; j < i; ++j) {
      REQUIRE(MORE_WORLD_ROWS[j].first != MORE_WORLD_ROWS[i].first);
    }
  }
  // Every one of them has clothes, every one but `no_toilets` has toilets, and the kinds bound to
  // no world fit each.
  for (const auto& row : MORE_WORLD_ROWS) {
    const Setting s = row.first;
    REQUIRE(has_clothes(s));
    REQUIRE(has_toilets(s) == (s != Setting::NoToilets));
    const auto unbound = std::to_array<EventKind>({
        Strip,
        Streaking,
        ChangingClothes,
        UsingToilet,
        Raining,
        Reading,
        FlashOfInspiration,
        Creating,
        HuntingTogether,
        SparringTogether,
    });
    for (const EventKind k : unbound) {
      REQUIRE(fits(k, s));
    }
  }
}

// §4.1, §4.2: the nature class's base is `modern`'s without the disco, the high-speed rail, the
// gallery and the house viewing, and with the road on foot and the carriage; its seven worlds each
// have their list, `drowned_world` and `frozen` the ones they had in the scifi class.
TEST_CASE("events::the_nature_class_and_its_seven_worlds") {
  const std::vector<EventKind> base_list{
      PoliceEncounter, Showering,    TakingSelfie,      Gaming,      WatchingShow,
      BusinessTrip,    Hospitalized, PostSurgery,       TempWork,    WantToQuitJob,
      OnACruise,       OnABus,       OnATaxi,           OnATrain,    OnAPlane,
      Driving,         SawBag,       SawClothes,        OutShopping, CyclingTogether,
      OnTheRoad,       OnACarriage,  CarBuyingTogether,
  };
  const std::vector<EventKind> modern = bound_kinds(Setting::Modern);
  for (const auto& entry : FIT_TABLE) {
    const EventKind k = entry.first;
    bool want = std::ranges::contains(modern, k);
    switch (k) {
    case DiscoTogether:
    case OnHighSpeedRailTogether:
    case AdmiringArt:
    case HouseViewingTogether:
      want = false;
      break;
    case OnTheRoad:
    case OnACarriage:
      want = true;
      break;
    default:
      break;
    }
    REQUIRE(std::ranges::contains(base_list, k) == want);
    REQUIRE(std::ranges::contains(base(WorldClass::Nature), k) == want);
  }
  for (const Setting s : {Setting::Nature, Setting::Steppe, Setting::Seaside}) {
    REQUIRE(bound_kinds(s) == base_list);
  }
  REQUIRE(
      bound_kinds(Setting::RemoteIsland) ==
      std::vector<EventKind>{
          PoliceEncounter,   Showering, TakingSelfie,  Gaming,      WatchingShow,    Hospitalized,
          PostSurgery,       TempWork,  WantToQuitJob, OnACruise,   OnABus,          OnATaxi,
          Driving,           SawBag,    SawClothes,    OutShopping, CyclingTogether, OnTheRoad,
          CarBuyingTogether,
      });
  REQUIRE(bound_kinds(Setting::WildWest) == std::vector<EventKind>{
                                                PoliceEncounter,
                                                Showering,
                                                WatchingShow,
                                                BusinessTrip,
                                                Hospitalized,
                                                PostSurgery,
                                                TempWork,
                                                WantToQuitJob,
                                                OnACruise,
                                                OnATrain,
                                                SawBag,
                                                SawClothes,
                                                OutShopping,
                                                CyclingTogether,
                                                OnTheRoad,
                                                OnACarriage,
                                                FightingTogether,
                                                CarBuyingTogether,
                                            });
  REQUIRE(bound_kinds(Setting::DrownedWorld) ==
          std::vector<EventKind>{OnACruise, FightingTogether});
  REQUIRE(bound_kinds(Setting::Frozen) == std::vector<EventKind>{
                                              Driving,
                                              CyclingTogether,
                                              OnTheRoad,
                                              FightingTogether,
                                              CarBuyingTogether,
                                          });
  const auto nature = std::to_array<Setting>({
      Setting::Nature,
      Setting::Steppe,
      Setting::Seaside,
      Setting::RemoteIsland,
      Setting::WildWest,
      Setting::DrownedWorld,
      Setting::Frozen,
  });
  for (const Setting s : Setting_ALL) {
    REQUIRE((class_(s) == WorldClass::Nature) == std::ranges::contains(nature, s));
  }
  // `nature` is a premise of the class; the six others are places.
  REQUIRE(is_premise(Setting::Nature));
  for (const Setting s : nature) {
    REQUIRE(is_premise(s) == (s == Setting::Nature));
    REQUIRE((has_clothes(s) && has_toilets(s)));
    REQUIRE((has_weapons(s) && has_firearms(s)));
  }
  // A world before industry stays in the fantasy class.
  const auto before_industry = std::to_array<Setting>({
      Setting::Rainforest,
      Setting::Paleolithic,
      Setting::DawnOfCreation,
      Setting::Vikings,
      Setting::DinosaurAge,
  });
  for (const Setting s : before_industry) {
    REQUIRE(class_(s) == WorldClass::Fantasy);
  }
  // Among several worlds a nature place gives what it has, as any place does, and is found by its
  // class.
  const Worlds village = worlds_of({Setting::Fantasy, Setting::Seaside, Setting::Drinkers});
  REQUIRE((fits(OnAPlane, village) && fits(FightingTogether, village)));
  REQUIRE((!fits(DiscoTogether, village) && !fits(AdmiringArt, village)));
  const auto of_nature = [](const Worlds& w) {
    return std::ranges::any_of(w.members(),
                               [](Setting s) { return class_(s) == WorldClass::Nature; });
  };
  REQUIRE((of_nature(village) && of_nature(Worlds(Setting::Seaside))));
  REQUIRE(!of_nature(worlds_of({Setting::Fantasy, Setting::Drinkers})));
}

// §3.2: a listless premise alone reads `modern`'s list, and laid over a place it brings none of it;
// fifty-seven of the eighty-two worlds are places.
TEST_CASE("events::a_premise_brings_no_list") {
  for (const Setting s : Setting_ALL) {
    REQUIRE(is_premise(s) == std::ranges::contains(PREMISES, s));
  }
  REQUIRE(Setting_ALL.size() - PREMISES.size() == 57);
  for (const Setting premise : LISTLESS) {
    REQUIRE(class_(premise) == WorldClass::Modern);
    for (const EventKind k : every()) {
      const bool bare = premise == Setting::Unclothed && std::ranges::contains(CLOTHES_KINDS, k);
      const bool modern = fits(k, Setting::Modern) && !bare;
      REQUIRE(fits(k, premise) == modern);
      // Over a place it adds nothing: `shang` has no plane and no selfie of its own.
      for (const Worlds& over :
           {worlds_of({Setting::Shang, premise}), worlds_of({premise, Setting::Shang})}) {
        REQUIRE(fits(k, over) == (fits(k, Setting::Shang) && !bare));
      }
      // With another premise and no place, `modern`'s list.
      const Worlds two = worlds_of({premise, Setting::EternalNight});
      REQUIRE(fits(k, two) == modern);
    }
  }
  for (const Setting premise : {Setting::PoliceState, Setting::AlienArrival}) {
    REQUIRE((fits(OnAPlane, premise) && fits(TakingSelfie, premise)));
    const Worlds court = worlds_of({Setting::Shang, premise});
    REQUIRE((!fits(OnAPlane, court) && !fits(TakingSelfie, court)));
  }
}

// Spec 2026-12-09-world-classes-six-together-actions-leaf-makeup-thunder-design.md §2.1; spec
// 2026-12-10-one-pass-over-the-worlds-the-nature-class-world-rules-four-give-items-and-two-life-
// events-design.md §3, §4.2. A premise is of the modern class, whose list it reads alone.
TEST_CASE("events::each_world_has_its_class") {
  using S = Setting;
  const std::vector<Setting> modern_class{
      S::Modern,          S::MonsterTrainer, S::IndustrialRevolution,
      S::CommunistUtopia, S::Dream,          S::WartimeSpy,
      S::Unclothed,       S::Technocracy,    S::Upheaval,
      S::Rebuilding,      S::AlienArrival,   S::UncannyPowers,
      S::Artists,         S::Philosophers,   S::Economists,
      S::EternalNight,    S::EternalDay,     S::Outbreak,
      S::SurvivalCrisis,  S::BoomYears,      S::GreatDepression,
      S::CrimeCity,       S::BeastfolkTown,  S::PoliceState,
      S::PenguinRule,     S::TimeCurrency,   S::Drinkers,
      S::ErosFirst,       S::NoUnderwear,    S::NoOuterwear,
      S::LeafClothes,     S::NoFirearms,     S::AlwaysRaining,
      S::NoToilets,       S::Undersea,
  };
  const std::vector<Setting> fantasy_class{
      S::Fantasy,    S::Ancient,       S::Medieval,      S::Renaissance,    S::AgeOfDiscovery,
      S::Mmorpg,     S::AncientRome,   S::AncientGreece, S::AncientEgypt,   S::Paleolithic,
      S::Shang,      S::BattleMaidens, S::WizardSchool,  S::DawnOfCreation, S::DarkAge,
      S::Rainforest, S::Harmony,       S::BodyCult,      S::ArabianNights,  S::NinjaVillage,
      S::FairyTale,  S::Vikings,       S::Vedic,         S::Mesopotamia,    S::DinosaurAge,
      S::Atlantis,   S::SlaveFeudal,   S::SilkRoad,      S::Mesoamerica,    S::LandOfTheDead,
  };
  const std::vector<Setting> scifi_class{
      S::Wasteland, S::Steampunk, S::Space, S::LastTrain, S::Atompunk, S::DeepSpace, S::MechaWar,
  };
  const std::vector<Setting> cyber_class{
      S::Cyberpunk,
      S::Digital,
      S::VideoGame,
  };
  const std::vector<Setting> nature_class{
      S::Steppe, S::DrownedWorld, S::Frozen, S::Nature, S::Seaside, S::RemoteIsland, S::WildWest,
  };
  const std::vector<std::pair<WorldClass, std::vector<Setting>>> classes{
      {WorldClass::Modern, modern_class}, {WorldClass::Fantasy, fantasy_class},
      {WorldClass::Scifi, scifi_class},   {WorldClass::Cyber, cyber_class},
      {WorldClass::Nature, nature_class},
  };
  std::vector<Setting> seen;
  for (const auto& [world_class, worlds] : classes) {
    for (const Setting s : worlds) {
      REQUIRE(class_(s) == world_class);
      REQUIRE(!std::ranges::contains(seen, s));
      seen.push_back(s);
    }
  }
  REQUIRE(seen.size() == Setting_ALL.size());
  REQUIRE(class_(Setting_default()) == WorldClass::Modern);
}

// Spec 2026-12-09-world-classes-six-together-actions-leaf-makeup-thunder-design.md §4.3: a car is
// bought in every world of the modern, scifi and cyber classes but `communist_utopia`, and in no
// fantasy one. Nor in `drowned_world` and `last_train`, which remove it (spec
// 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md §6.1).
TEST_CASE("events::every_world_class_but_fantasy_buys_cars") {
  for (const Setting s : Setting_ALL) {
    REQUIRE(fits(CarBuyingTogether, s) ==
            (class_(s) != WorldClass::Fantasy && s != Setting::CommunistUtopia &&
             s != Setting::DrownedWorld && s != Setting::LastTrain));
  }
}

// The worlds whose column copies another's (§7.3).
TEST_CASE("events::some_worlds_copy_a_column") {
  using S = Setting;
  const auto copies = std::to_array<std::pair<Setting, Setting>>({
      {S::AgeOfDiscovery, S::Renaissance},
      {S::IndustrialRevolution, S::Steampunk},
      {S::Medieval, S::Ancient},
      {S::AncientGreece, S::AncientRome},
      {S::AncientEgypt, S::AncientRome},
      {S::Space, S::Cyberpunk},
      {S::BattleMaidens, S::Fantasy},
  });
  for (const EventKind k : every()) {
    for (const auto& [copy, source] : copies) {
      REQUIRE(fits(k, copy) == fits(k, source));
    }
  }
}

// Spec 2026-12-09-unclothed-world-battle-maidens-and-four-wear-styles-design.md §2.1.
TEST_CASE("events::strip_and_streaking_fit_every_world_but_unclothed") {
  for (const Setting s : Setting_ALL) {
    REQUIRE(fits(Strip, s) == has_clothes(s));
    REQUIRE(fits(Streaking, s) == has_clothes(s));
  }
  REQUIRE(!has_clothes(Setting::Unclothed));
  REQUIRE(has_clothes(Setting::BattleMaidens));
}

TEST_CASE("events::every_other_kind_fits_every_world") {
  for (const EventKind k : every()) {
    const bool bound =
        std::ranges::any_of(FIT_TABLE, [k](const auto& row) { return row.first == k; });
    if (bound || k == Strip || k == Streaking || k == ChangingClothes || k == WatchingTv ||
        k == ListeningToRadio || k == ReadingNewspaper) {
      continue;
    }
    for (const Setting setting : Setting_ALL) {
      REQUIRE(fits(k, setting));
    }
  }
}

// Spec 2026-12-09-card-v1-6-1-design.md §5.4.
TEST_CASE("events::an_animal_she_loves_weighs_the_encounters") {
  const auto with = [](bool animal_lover, bool bird_lover) {
    return PersonaTraits{.animal_lover = animal_lover, .bird_lover = bird_lover};
  };
  const auto f = trait_factor;
  const auto cases = std::to_array<std::tuple<PersonaTraits, double, double>>({
      {with(false, false), 1.0, 1.0},
      {with(true, false), PREFERENCE_FACTOR, 1.0},
      {with(true, true), PREFERENCE_FACTOR, PREFERENCE_FACTOR},
  });
  for (const auto& [p, animal, bird] : cases) {
    REQUIRE(std::abs(f(AnimalEncounter, p) - animal) < 1e-9);
    REQUIRE(std::abs(f(BirdEncounter, p) - bird) < 1e-9);
    REQUIRE(std::abs(f(Reading, p) - 1.0) < 1e-9);
    // Neither is gated, whatever the card says.
    for (const EventKind k : {AnimalEncounter, BirdEncounter}) {
      REQUIRE(passes_gate(k, 3, p, false));
    }
  }
}

TEST_CASE("events::modern_only_kinds_never_fit_fantasy") {
  for (const EventKind k : every()) {
    REQUIRE(fits(k, Setting::Modern) == !std::ranges::contains(FANTASY_ONLY, k));
    REQUIRE(fits(k, Setting::Fantasy) == !std::ranges::contains(MODERN_ONLY, k));
  }
}

TEST_CASE("events::strip_is_a_short_photo_kind") {
  REQUIRE(category(Strip) == EventCategory::Short);
  REQUIRE(is_photo(Strip));
  REQUIRE(EventKind_parse("strip") == Strip);
  REQUIRE(fits(Strip, Setting::Fantasy));
}

TEST_CASE("events::strip_follows_desire_and_leads_to_sex") {
  REQUIRE(follows(SuddenDesire, Strip));
  REQUIRE(follows(Strip, HavingSex));
}

TEST_CASE("events::EventCategory wire string table round-trips") {
  const auto table = std::to_array<Wire<EventCategory>>({
      {EventCategory::Short, "short"},
      {EventCategory::Mid, "mid"},
      {EventCategory::Body, "body"},
      {EventCategory::Trip, "trip"},
  });
  for (const auto& [value, wire] : table) {
    REQUIRE(Json(value).get<std::string>() == wire);
    REQUIRE(Json(std::string{wire}).get<EventCategory>() == value);
  }
}

TEST_CASE("events::EventCategory rejects an unknown wire string") {
  REQUIRE_THROWS_AS(Json("no_such_variant").get<EventCategory>(), Json::exception);
  REQUIRE_THROWS_AS(Json("Short").get<EventCategory>(), Json::exception);
  REQUIRE_THROWS_AS(Json(1).get<EventCategory>(), Json::exception);
}

TEST_CASE("events::EventKind wire string table round-trips") {
  const auto table = std::to_array<Wire<EventKind>>({
      {EventKind::PoliceEncounter, "police_encounter"},
      {EventKind::AnimalEncounter, "animal_encounter"},
      {EventKind::HitStranger, "hit_stranger"},
      {EventKind::HitSuperior, "hit_superior"},
      {EventKind::HitClient, "hit_client"},
      {EventKind::SuddenDesire, "sudden_desire"},
      {EventKind::Showering, "showering"},
      {EventKind::Bathing, "bathing"},
      {EventKind::OnTheWay, "on_the_way"},
      {EventKind::PeriodScare, "period_scare"},
      {EventKind::PregnancyScare, "pregnancy_scare"},
      {EventKind::GotBumped, "got_bumped"},
      {EventKind::WantQuarrel, "want_quarrel"},
      {EventKind::WantQuarrelStranger, "want_quarrel_stranger"},
      {EventKind::WantQuarrelSuperior, "want_quarrel_superior"},
      {EventKind::WantQuarrelClient, "want_quarrel_client"},
      {EventKind::ScoldedByStranger, "scolded_by_stranger"},
      {EventKind::ScoldedBySuperior, "scolded_by_superior"},
      {EventKind::ScoldedByClient, "scolded_by_client"},
      {EventKind::SawBag, "saw_bag"},
      {EventKind::SawClothes, "saw_clothes"},
      {EventKind::AdmiringScenery, "admiring_scenery"},
      {EventKind::AdmiringArt, "admiring_art"},
      {EventKind::TakingSelfie, "taking_selfie"},
      {EventKind::TempWork, "temp_work"},
      {EventKind::ExMessage, "ex_message"},
      {EventKind::GotHitByStranger, "got_hit_by_stranger"},
      {EventKind::GotHitBySuperior, "got_hit_by_superior"},
      {EventKind::GotHitByClient, "got_hit_by_client"},
      {EventKind::Breakup, "breakup"},
      {EventKind::WorkingOut, "working_out"},
      {EventKind::Reading, "reading"},
      {EventKind::Gaming, "gaming"},
      {EventKind::AwayFromPhone, "away_from_phone"},
      {EventKind::Unwell, "unwell"},
      {EventKind::Irritable, "irritable"},
      {EventKind::Busy, "busy"},
      {EventKind::InBattle, "in_battle"},
      {EventKind::Asleep, "asleep"},
      {EventKind::OutShopping, "out_shopping"},
      {EventKind::BrosGathering, "bros_gathering"},
      {EventKind::SisGathering, "sis_gathering"},
      {EventKind::OnTheRoad, "on_the_road"},
      {EventKind::WatchingShow, "watching_show"},
      {EventKind::HavingSex, "having_sex"},
      {EventKind::WantToGoOut, "want_to_go_out"},
      {EventKind::WantToGoHome, "want_to_go_home"},
      {EventKind::Sick, "sick"},
      {EventKind::Period, "period"},
      {EventKind::Hospitalized, "hospitalized"},
      {EventKind::PostSurgery, "post_surgery"},
      {EventKind::BusinessTrip, "business_trip"},
      {EventKind::ShortTrip, "short_trip"},
      {EventKind::LongTrip, "long_trip"},
      {EventKind::HometownVisit, "hometown_visit"},
      {EventKind::TakingSpace, "taking_space"},
      {EventKind::FellOut, "fell_out"},
      {EventKind::TakenAway, "taken_away"},
      {EventKind::TravelingTogether, "traveling_together"},
      {EventKind::Strip, "strip"},
      {EventKind::BirdEncounter, "bird_encounter"},
      {EventKind::ExWantsBack, "ex_wants_back"},
      {EventKind::WantToQuitJob, "want_to_quit_job"},
      {EventKind::PonderingLife, "pondering_life"},
      {EventKind::Streaking, "streaking"},
      {EventKind::WantToSeeSea, "want_to_see_sea"},
      {EventKind::WantHotSpring, "want_hot_spring"},
      {EventKind::WantSauna, "want_sauna"},
      {EventKind::GotLost, "got_lost"},
      {EventKind::Drinking, "drinking"},
      {EventKind::Smoking, "smoking"},
      {EventKind::SmokingWeed, "smoking_weed"},
      {EventKind::JustHaveSex, "just_have_sex"},
      {EventKind::Masturbating, "masturbating"},
      {EventKind::MissedRide, "missed_ride"},
      {EventKind::OnABoat, "on_a_boat"},
      {EventKind::OnACruise, "on_a_cruise"},
      {EventKind::OnABus, "on_a_bus"},
      {EventKind::OnATrain, "on_a_train"},
      {EventKind::OnAPlane, "on_a_plane"},
      {EventKind::Driving, "driving"},
      {EventKind::OnATaxi, "on_a_taxi"},
      {EventKind::OnACarriage, "on_a_carriage"},
      {EventKind::BathingTogether, "bathing_together"},
      {EventKind::OnADate, "on_a_date"},
      {EventKind::UsingToilet, "using_toilet"},
      {EventKind::Raining, "raining"},
      {EventKind::Snowing, "snowing"},
      {EventKind::Thundering, "thundering"},
      {EventKind::DoingMakeup, "doing_makeup"},
      {EventKind::ChangingClothes, "changing_clothes"},
      {EventKind::FlashOfInspiration, "flash_of_inspiration"},
      {EventKind::Creating, "creating"},
      {EventKind::WatchingTv, "watching_tv"},
      {EventKind::ListeningToRadio, "listening_to_radio"},
      {EventKind::ReadingNewspaper, "reading_newspaper"},
      {EventKind::WantToPlayWater, "want_to_play_water"},
      {EventKind::WantToSwim, "want_to_swim"},
      {EventKind::ShoweringTogether, "showering_together"},
      {EventKind::SaunaTogether, "sauna_together"},
      {EventKind::UsingToiletTogether, "using_toilet_together"},
      {EventKind::SmokingTogether, "smoking_together"},
      {EventKind::AsleepTogether, "asleep_together"},
      {EventKind::HavingSexTogether, "having_sex_together"},
      {EventKind::WalkingTogether, "walking_together"},
      {EventKind::SmokingWeedTogether, "smoking_weed_together"},
      {EventKind::JoggingTogether, "jogging_together"},
      {EventKind::YogaTogether, "yoga_together"},
      {EventKind::StargazingTogether, "stargazing_together"},
      {EventKind::HorseRidingTogether, "horse_riding_together"},
      {EventKind::StreakingTogether, "streaking_together"},
      {EventKind::DrinkingTogether, "drinking_together"},
      {EventKind::HotSpringTogether, "hot_spring_together"},
      {EventKind::FightingTogether, "fighting_together"},
      {EventKind::WorkingOutTogether, "working_out_together"},
      {EventKind::SwimmingTogether, "swimming_together"},
      {EventKind::ScubaDivingTogether, "scuba_diving_together"},
      {EventKind::SurfingTogether, "surfing_together"},
      {EventKind::WindsurfingTogether, "windsurfing_together"},
      {EventKind::CyclingTogether, "cycling_together"},
      {EventKind::HikingTogether, "hiking_together"},
      {EventKind::SkiingTogether, "skiing_together"},
      {EventKind::DancingTogether, "dancing_together"},
      {EventKind::AdventuringTogether, "adventuring_together"},
      {EventKind::PlayingWithFireTogether, "playing_with_fire_together"},
      {EventKind::SingingTogether, "singing_together"},
      {EventKind::SkinnyDippingTogether, "skinny_dipping_together"},
      {EventKind::FreeDivingTogether, "free_diving_together"},
      {EventKind::NakedSurfingTogether, "naked_surfing_together"},
      {EventKind::CommittingCrimeTogether, "committing_crime_together"},
      {EventKind::FishingTogether, "fishing_together"},
      {EventKind::NakedHorseRidingTogether, "naked_horse_riding_together"},
      {EventKind::NakedYogaTogether, "naked_yoga_together"},
      {EventKind::NakedHikingTogether, "naked_hiking_together"},
      {EventKind::NakedSkiingTogether, "naked_skiing_together"},
      {EventKind::NakedHotSpringTogether, "naked_hot_spring_together"},
      {EventKind::NakedDancingTogether, "naked_dancing_together"},
      {EventKind::MassagingTogether, "massaging_together"},
      {EventKind::NakedMassagingTogether, "naked_massaging_together"},
      {EventKind::DiscoTogether, "disco_together"},
      {EventKind::RockClimbingTogether, "rock_climbing_together"},
      {EventKind::EatingMushroomsTogether, "eating_mushrooms_together"},
      {EventKind::SunbathingTogether, "sunbathing_together"},
      {EventKind::HouseViewingTogether, "house_viewing_together"},
      {EventKind::EatingHotpotTogether, "eating_hotpot_together"},
      {EventKind::OnHighSpeedRailTogether, "on_high_speed_rail_together"},
      {EventKind::EatingTogether, "eating_together"},
      {EventKind::DrinkingMilkTeaTogether, "drinking_milk_tea_together"},
      {EventKind::CookingTogether, "cooking_together"},
      {EventKind::FormalDinnerTogether, "formal_dinner_together"},
      {EventKind::SparringTogether, "sparring_together"},
      {EventKind::QuarrelingTogether, "quarreling_together"},
      {EventKind::CarBuyingTogether, "car_buying_together"},
      {EventKind::CampingTogether, "camping_together"},
      {EventKind::BarbecuingTogether, "barbecuing_together"},
      {EventKind::HuntingTogether, "hunting_together"},
      {EventKind::FarmingTogether, "farming_together"},
      {EventKind::CatchingFishTogether, "catching_fish_together"},
      {EventKind::NakedCatchingFishTogether, "naked_catching_fish_together"},
      {EventKind::EatingSeafoodTogether, "eating_seafood_together"},
      {EventKind::CustomTogether, "custom_together"},
  });
  REQUIRE(table.size() == EventKind_ALL.size() + EventKind_SPECIAL.size());
  for (const auto& [value, wire] : table) {
    REQUIRE(Json(value).get<std::string>() == wire);
    REQUIRE(Json(std::string{wire}).get<EventKind>() == value);
    REQUIRE(as_str(value) == wire);
  }
}

TEST_CASE("events::EventKind rejects an unknown wire string") {
  REQUIRE_THROWS_AS(Json("no_such_variant").get<EventKind>(), Json::exception);
  REQUIRE_THROWS_AS(Json("PoliceEncounter").get<EventKind>(), Json::exception);
  REQUIRE_THROWS_AS(Json("").get<EventKind>(), Json::exception);
  REQUIRE_THROWS_AS(Json(1).get<EventKind>(), Json::exception);
}

TEST_CASE("events::EventKind_ALL and EventKind_SPECIAL hold every kind exactly once") {
  constexpr std::size_t KINDS = 161;
  REQUIRE(static_cast<std::size_t>(CustomTogether) + 1 == KINDS);
  REQUIRE(EventKind_ALL.size() + EventKind_SPECIAL.size() == KINDS);
  std::set<EventKind> seen;
  for (const EventKind k : every()) {
    REQUIRE(seen.insert(k).second);
  }
  for (std::size_t i = 0; i < KINDS; ++i) {
    REQUIRE(seen.contains(static_cast<EventKind>(i)));
  }
}

TEST_CASE("events::EventKind_parse reads every stored string and no other") {
  std::set<std::string_view> names;
  for (const EventKind k : every()) {
    REQUIRE(names.insert(as_str(k)).second);
    REQUIRE(EventKind_parse(as_str(k)) == k);
  }
  REQUIRE(EventKind_parse("") == std::nullopt);
  REQUIRE(EventKind_parse("Police_Encounter") == std::nullopt);
  REQUIRE(EventKind_parse(" police_encounter") == std::nullopt);
  REQUIRE(EventKind_parse("police_encounter ") == std::nullopt);
}

TEST_CASE("events::rule reads each kind's weight, cooldown and length from its row") {
  using Row = std::tuple<EventKind, double, std::int64_t, Lasts>;
  const auto rows = std::to_array<Row>({
      {PoliceEncounter, 1.0, 48, Lasts{Lasts::Minutes(30)}},
      {AnimalEncounter, 3.0, 12, Lasts{Lasts::Hours(1, 1)}},
      {HitStranger, 0.16666666666666666, 336, Lasts{Lasts::Hours(1, 1)}},
      {HitSuperior, 0.16666666666666666, 336, Lasts{Lasts::Hours(1, 1)}},
      {HitClient, 0.16666666666666666, 336, Lasts{Lasts::Hours(1, 1)}},
      {SuddenDesire, 2.0, 24, Lasts{Lasts::Hours(1, 1)}},
      {Showering, 2.0, 12, Lasts{Lasts::Minutes(30)}},
      {Bathing, 1.0, 48, Lasts{Lasts::Hours(1, 1)}},
      {OnTheWay, 2.0, 12, Lasts{Lasts::Minutes(30)}},
      {PeriodScare, 0.5, 0, Lasts{Lasts::Hours(24, 144)}},
      {PregnancyScare, 0.5, 1440, Lasts{Lasts::Hours(1, 1)}},
      {GotBumped, 1.0, 72, Lasts{Lasts::Minutes(30)}},
      {WantQuarrel, 0.25, 48, Lasts{Lasts::Hours(1, 1)}},
      {WantQuarrelStranger, 0.25, 48, Lasts{Lasts::Hours(1, 1)}},
      {WantQuarrelSuperior, 0.25, 48, Lasts{Lasts::Hours(1, 1)}},
      {WantQuarrelClient, 0.25, 48, Lasts{Lasts::Hours(1, 1)}},
      {ScoldedByStranger, 0.3333333333333333, 72, Lasts{Lasts::Hours(1, 1)}},
      {ScoldedBySuperior, 0.3333333333333333, 72, Lasts{Lasts::Hours(1, 1)}},
      {ScoldedByClient, 0.3333333333333333, 72, Lasts{Lasts::Hours(1, 1)}},
      {SawBag, 2.0, 48, Lasts{Lasts::Hours(1, 1)}},
      {SawClothes, 2.0, 48, Lasts{Lasts::Hours(1, 1)}},
      {AdmiringScenery, 2.0, 24, Lasts{Lasts::Hours(1, 1)}},
      {AdmiringArt, 1.0, 48, Lasts{Lasts::Hours(1, 1)}},
      {TakingSelfie, 2.0, 24, Lasts{Lasts::Minutes(30)}},
      {TempWork, 3.0, 24, Lasts{Lasts::Hours(4, 4)}},
      {ExMessage, 1.0, 72, Lasts{Lasts::Hours(3, 3)}},
      {GotHitByStranger, 0.16666666666666666, 336, Lasts{Lasts::Hours(4, 4)}},
      {GotHitBySuperior, 0.16666666666666666, 336, Lasts{Lasts::Hours(4, 4)}},
      {GotHitByClient, 0.16666666666666666, 336, Lasts{Lasts::Hours(4, 4)}},
      {Breakup, 0.5, 720, Lasts{Lasts::Hours(4, 4)}},
      {WorkingOut, 2.0, 24, Lasts{Lasts::Hours(1, 2)}},
      {Reading, 2.0, 12, Lasts{Lasts::Hours(1, 3)}},
      {Gaming, 2.0, 12, Lasts{Lasts::Hours(2, 4)}},
      {AwayFromPhone, 1.0, 48, Lasts{Lasts::Hours(1, 3)}},
      {Unwell, 1.0, 24, Lasts{Lasts::Hours(1, 4)}},
      {Irritable, 1.0, 24, Lasts{Lasts::Hours(2, 4)}},
      {Busy, 2.0, 12, Lasts{Lasts::Hours(1, 3)}},
      {InBattle, 1.0, 48, Lasts{Lasts::Hours(2, 4)}},
      {Asleep, 2.0, 24, Lasts{Lasts::Hours(1, 4)}},
      {OutShopping, 2.0, 24, Lasts{Lasts::Hours(2, 4)}},
      {BrosGathering, 1.0, 72, Lasts{Lasts::Hours(2, 4)}},
      {SisGathering, 1.0, 72, Lasts{Lasts::Hours(2, 4)}},
      {OnTheRoad, 2.0, 24, Lasts{Lasts::Hours(2, 4)}},
      {WatchingShow, 1.0, 72, Lasts{Lasts::Hours(2, 3)}},
      {HavingSex, 1.0, 48, Lasts{Lasts::Hours(1, 2)}},
      {WantToGoOut, 1.0, 24, Lasts{Lasts::Hours(1, 3)}},
      {WantToGoHome, 1.0, 24, Lasts{Lasts::Hours(1, 3)}},
      {Sick, 3.0, 336, Lasts{Lasts::Hours(24, 72)}},
      {Period, 3.0, 672, Lasts{Lasts::Hours(24, 120)}},
      {Hospitalized, 0.5, 1440, Lasts{Lasts::Hours(48, 120)}},
      {PostSurgery, 0.5, 2160, Lasts{Lasts::Hours(72, 168)}},
      {BusinessTrip, 3.0, 0, Lasts{Lasts::Hours(24, 24)}},
      {ShortTrip, 2.0, 0, Lasts{Lasts::Hours(48, 48)}},
      {LongTrip, 1.0, 0, Lasts{Lasts::Hours(72, 168)}},
      {HometownVisit, 1.0, 0, Lasts{Lasts::Hours(72, 72)}},
      {Strip, 1.0, 48, Lasts{Lasts::Minutes(30)}},
      {BirdEncounter, 2.0, 12, Lasts{Lasts::Minutes(30)}},
      {ExWantsBack, 0.5, 720, Lasts{Lasts::Hours(1, 1)}},
      {WantToQuitJob, 1.0, 168, Lasts{Lasts::Hours(1, 1)}},
      {PonderingLife, 2.0, 48, Lasts{Lasts::Hours(1, 1)}},
      {Streaking, 0.5, 720, Lasts{Lasts::Minutes(30)}},
      {WantToSeeSea, 2.0, 72, Lasts{Lasts::Hours(1, 1)}},
      {WantHotSpring, 1.0, 72, Lasts{Lasts::Hours(1, 1)}},
      {WantSauna, 1.0, 72, Lasts{Lasts::Hours(1, 1)}},
      {GotLost, 3.0, 48, Lasts{Lasts::Hours(1, 1)}},
      {Drinking, 2.0, 12, Lasts{Lasts::Minutes(30)}},
      {Smoking, 2.0, 12, Lasts{Lasts::Minutes(30)}},
      {SmokingWeed, 2.0, 12, Lasts{Lasts::Minutes(30)}},
      {JustHaveSex, 1.0, 48, Lasts{Lasts::Minutes(30)}},
      {Masturbating, 1.0, 24, Lasts{Lasts::Minutes(30)}},
      {MissedRide, 3.0, 48, Lasts{Lasts::Hours(1, 1)}},
      {OnABoat, 1.0, 48, Lasts{Lasts::Hours(1, 2)}},
      {OnACruise, 1.0, 48, Lasts{Lasts::Hours(2, 4)}},
      {OnABus, 1.0, 48, Lasts{Lasts::Hours(2, 4)}},
      {OnATrain, 1.0, 48, Lasts{Lasts::Hours(2, 4)}},
      {OnAPlane, 1.0, 48, Lasts{Lasts::Hours(2, 4)}},
      {Driving, 1.0, 48, Lasts{Lasts::Hours(1, 3)}},
      {OnATaxi, 1.0, 48, Lasts{Lasts::Hours(1, 1)}},
      {OnACarriage, 1.0, 48, Lasts{Lasts::Hours(1, 3)}},
      {UsingToilet, 1.0, 12, Lasts{Lasts::Minutes(30)}},
      {Raining, 2.0, 24, Lasts{Lasts::Hours(1, 1)}},
      {Snowing, 1.0, 48, Lasts{Lasts::Hours(1, 1)}},
      {DoingMakeup, 2.0, 24, Lasts{Lasts::Minutes(30)}},
      {ChangingClothes, 2.0, 12, Lasts{Lasts::Minutes(30)}},
      {Thundering, 2.0, 24, Lasts{Lasts::Minutes(30)}},
      {FlashOfInspiration, 2.0, 24, Lasts{Lasts::Minutes(30)}},
      {Creating, 2.0, 24, Lasts{Lasts::Hours(1, 1)}},
      {WatchingTv, 2.0, 12, Lasts{Lasts::Hours(1, 1)}},
      {ListeningToRadio, 2.0, 24, Lasts{Lasts::Minutes(30)}},
      {ReadingNewspaper, 1.0, 24, Lasts{Lasts::Minutes(30)}},
      {WantToPlayWater, 1.0, 72, Lasts{Lasts::Hours(1, 1)}},
      {WantToSwim, 1.0, 72, Lasts{Lasts::Hours(1, 1)}},
      {TakingSpace, 0.0, 0, Lasts{Lasts::Hours(12, 24)}},
      {FellOut, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {TakenAway, 0.0, 0, Lasts{Lasts::Hours(12, 12)}},
      {TravelingTogether, 0.0, 0, Lasts{Lasts::Hours(48, 72)}},
      {BathingTogether, 0.0, 0, Lasts{Lasts::Minutes(30)}},
      {OnADate, 0.0, 0, Lasts{Lasts::Hours(1, 4)}},
      {ShoweringTogether, 0.0, 0, Lasts{Lasts::Minutes(30)}},
      {SaunaTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {UsingToiletTogether, 0.0, 0, Lasts{Lasts::Minutes(30)}},
      {SmokingTogether, 0.0, 0, Lasts{Lasts::Minutes(30)}},
      {AsleepTogether, 0.0, 0, Lasts{Lasts::Hours(1, 4)}},
      {HavingSexTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {WalkingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {SmokingWeedTogether, 0.0, 0, Lasts{Lasts::Minutes(30)}},
      {JoggingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {YogaTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {StargazingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {HorseRidingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {StreakingTogether, 0.0, 0, Lasts{Lasts::Minutes(30)}},
      {DrinkingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {HotSpringTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {FightingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 2)}},
      {WorkingOutTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {SwimmingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {ScubaDivingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {SurfingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {WindsurfingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {CyclingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {HikingTogether, 0.0, 0, Lasts{Lasts::Hours(2, 3)}},
      {SkiingTogether, 0.0, 0, Lasts{Lasts::Hours(2, 3)}},
      {DancingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {AdventuringTogether, 0.0, 0, Lasts{Lasts::Hours(2, 3)}},
      {PlayingWithFireTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {SingingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {SkinnyDippingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {FreeDivingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {NakedSurfingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {CommittingCrimeTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {FishingTogether, 0.0, 0, Lasts{Lasts::Hours(2, 3)}},
      {NakedHorseRidingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {NakedYogaTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {NakedHikingTogether, 0.0, 0, Lasts{Lasts::Hours(2, 3)}},
      {NakedSkiingTogether, 0.0, 0, Lasts{Lasts::Hours(2, 3)}},
      {NakedHotSpringTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {NakedDancingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {MassagingTogether, 0.0, 0, Lasts{Lasts::Minutes(30)}},
      {NakedMassagingTogether, 0.0, 0, Lasts{Lasts::Minutes(30)}},
      {DiscoTogether, 0.0, 0, Lasts{Lasts::Hours(2, 3)}},
      {RockClimbingTogether, 0.0, 0, Lasts{Lasts::Hours(2, 3)}},
      {EatingMushroomsTogether, 0.0, 0, Lasts{Lasts::Hours(2, 3)}},
      {SunbathingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {HouseViewingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {EatingHotpotTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {OnHighSpeedRailTogether, 0.0, 0, Lasts{Lasts::Hours(2, 3)}},
      {EatingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {DrinkingMilkTeaTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {CookingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {FormalDinnerTogether, 0.0, 0, Lasts{Lasts::Hours(2, 3)}},
      {SparringTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {QuarrelingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {CarBuyingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {CampingTogether, 0.0, 0, Lasts{Lasts::Hours(2, 3)}},
      {BarbecuingTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {HuntingTogether, 0.0, 0, Lasts{Lasts::Hours(2, 3)}},
      {FarmingTogether, 0.0, 0, Lasts{Lasts::Hours(2, 3)}},
      {CatchingFishTogether, 0.0, 0, Lasts{Lasts::Hours(2, 3)}},
      {NakedCatchingFishTogether, 0.0, 0, Lasts{Lasts::Hours(2, 3)}},
      {EatingSeafoodTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
      {CustomTogether, 0.0, 0, Lasts{Lasts::Hours(1, 1)}},
  });
  REQUIRE(rows.size() == EventKind_ALL.size() + EventKind_SPECIAL.size());
  for (const auto& [kind, weight, cooldown_hours, lasts] : rows) {
    const Rule r = rule(kind);
    REQUIRE(r.weight == weight);
    REQUIRE(r.cooldown_hours == cooldown_hours);
    REQUIRE(r.lasts.value.index() == lasts.value.index());
    if (const auto* minutes = std::get_if<Lasts::Minutes>(&lasts.value)) {
      REQUIRE(std::get<Lasts::Minutes>(r.lasts.value)._0 == minutes->_0);
    } else {
      const auto& hours = std::get<Lasts::Hours>(lasts.value);
      REQUIRE(std::get<Lasts::Hours>(r.lasts.value)._0 == hours._0);
      REQUIRE(std::get<Lasts::Hours>(r.lasts.value)._1 == hours._1);
    }
  }
}

TEST_CASE("events::a drawable kind has a positive weight and a placed kind has none") {
  for (const EventKind k : EventKind_ALL) {
    REQUIRE(rule(k).weight > 0.0);
  }
  for (const EventKind k : EventKind_SPECIAL) {
    REQUIRE(rule(k).weight == 0.0);
    REQUIRE(rule(k).cooldown_hours == 0);
  }
}

TEST_CASE("events::the categories hold 100, 52, 4 and 5 of the 161 kinds") {
  std::array<std::size_t, 4> counts{};
  for (const EventKind k : every()) {
    counts.at(static_cast<std::size_t>(category(k))) += 1;
  }
  // short, mid, body, trip
  REQUIRE(counts == std::array<std::size_t, 4>{100, 52, 4, 5});
}

TEST_CASE("events::each placed kind sits in the category its row gives it") {
  const auto table = std::to_array<std::pair<EventKind, EventCategory>>({
      {TakingSpace, EventCategory::Mid},
      {FellOut, EventCategory::Mid},
      {TakenAway, EventCategory::Mid},
      {TravelingTogether, EventCategory::Trip},
      {BathingTogether, EventCategory::Short},
      {OnADate, EventCategory::Short},
      {ShoweringTogether, EventCategory::Short},
      {SaunaTogether, EventCategory::Short},
      {UsingToiletTogether, EventCategory::Short},
      {SmokingTogether, EventCategory::Short},
      {AsleepTogether, EventCategory::Mid},
      {HavingSexTogether, EventCategory::Short},
      {WalkingTogether, EventCategory::Short},
      {SmokingWeedTogether, EventCategory::Short},
      {JoggingTogether, EventCategory::Short},
      {YogaTogether, EventCategory::Short},
      {StargazingTogether, EventCategory::Short},
      {HorseRidingTogether, EventCategory::Short},
      {StreakingTogether, EventCategory::Short},
      {DrinkingTogether, EventCategory::Short},
      {HotSpringTogether, EventCategory::Short},
      {FightingTogether, EventCategory::Mid},
      {WorkingOutTogether, EventCategory::Short},
      {SwimmingTogether, EventCategory::Short},
      {ScubaDivingTogether, EventCategory::Short},
      {SurfingTogether, EventCategory::Short},
      {WindsurfingTogether, EventCategory::Short},
      {CyclingTogether, EventCategory::Short},
      {HikingTogether, EventCategory::Mid},
      {SkiingTogether, EventCategory::Mid},
      {DancingTogether, EventCategory::Short},
      {AdventuringTogether, EventCategory::Mid},
      {PlayingWithFireTogether, EventCategory::Short},
      {SingingTogether, EventCategory::Short},
      {SkinnyDippingTogether, EventCategory::Short},
      {FreeDivingTogether, EventCategory::Short},
      {NakedSurfingTogether, EventCategory::Short},
      {CommittingCrimeTogether, EventCategory::Short},
      {FishingTogether, EventCategory::Mid},
      {NakedHorseRidingTogether, EventCategory::Short},
      {NakedYogaTogether, EventCategory::Short},
      {NakedHikingTogether, EventCategory::Mid},
      {NakedSkiingTogether, EventCategory::Mid},
      {NakedHotSpringTogether, EventCategory::Short},
      {NakedDancingTogether, EventCategory::Short},
      {MassagingTogether, EventCategory::Short},
      {NakedMassagingTogether, EventCategory::Short},
      {DiscoTogether, EventCategory::Mid},
      {RockClimbingTogether, EventCategory::Mid},
      {EatingMushroomsTogether, EventCategory::Mid},
      {SunbathingTogether, EventCategory::Short},
      {HouseViewingTogether, EventCategory::Short},
      {EatingHotpotTogether, EventCategory::Short},
      {OnHighSpeedRailTogether, EventCategory::Mid},
      {EatingTogether, EventCategory::Short},
      {DrinkingMilkTeaTogether, EventCategory::Short},
      {CookingTogether, EventCategory::Short},
      {FormalDinnerTogether, EventCategory::Mid},
      {SparringTogether, EventCategory::Short},
      {QuarrelingTogether, EventCategory::Short},
      {CarBuyingTogether, EventCategory::Short},
      {CampingTogether, EventCategory::Mid},
      {BarbecuingTogether, EventCategory::Short},
      {HuntingTogether, EventCategory::Mid},
      {FarmingTogether, EventCategory::Mid},
      {CatchingFishTogether, EventCategory::Mid},
      {NakedCatchingFishTogether, EventCategory::Mid},
      {EatingSeafoodTogether, EventCategory::Short},
      {CustomTogether, EventCategory::Short},
  });
  REQUIRE(table.size() == EventKind_SPECIAL.size());
  for (std::size_t i = 0; i < table.size(); ++i) {
    REQUIRE(table.at(i).first == EventKind_SPECIAL.at(i));
    REQUIRE(category(table.at(i).first) == table.at(i).second);
  }
}

TEST_CASE("events::the together groups hold 1, 14, 15 and 34 kinds, and 97 are in none") {
  // general, nude, thrill, sex, none
  std::array<std::size_t, 5> counts{};
  for (const EventKind k : every()) {
    const std::optional<ActionGroup> group = together_group(k);
    counts.at(group ? static_cast<std::size_t>(*group) : 4) += 1;
  }
  REQUIRE(counts[static_cast<std::size_t>(ActionGroup::Sex)] == 1);
  REQUIRE(counts[static_cast<std::size_t>(ActionGroup::Nude)] == 14);
  REQUIRE(counts[static_cast<std::size_t>(ActionGroup::Thrill)] == 15);
  REQUIRE(counts[static_cast<std::size_t>(ActionGroup::General)] == 34);
  REQUIRE(counts[4] == 97);
}

TEST_CASE("events::ten kinds may take a persona offline") {
  const auto offline = std::to_array<EventKind>({
      AwayFromPhone,
      Busy,
      InBattle,
      Asleep,
      OutShopping,
      BrosGathering,
      SisGathering,
      HavingSex,
      TakingSpace,
      TakenAway,
  });
  for (const EventKind k : every()) {
    REQUIRE(may_be_offline(k) == std::ranges::contains(offline, k));
  }
}

TEST_CASE("events::only the two scares are false alarms") {
  for (const EventKind k : every()) {
    REQUIRE(is_false_alarm(k) == (k == PeriodScare || k == PregnancyScare));
  }
}

TEST_CASE("events::the sex kinds and the kinds she wakes from") {
  REQUIRE(EventKind_SEX == std::array<EventKind, 3>{HavingSex, JustHaveSex, HavingSexTogether});
  REQUIRE(EventKind_WAKES_FROM == std::array<EventKind, 2>{AsleepTogether, HavingSexTogether});
}

TEST_CASE("events::Setting_ALL lists every enumerator once, in declaration order") {
  REQUIRE(Setting_ALL.size() == 82);
  for (std::size_t i = 0; i < Setting_ALL.size(); ++i) {
    REQUIRE(static_cast<std::size_t>(Setting_ALL[i]) == i);
  }
  REQUIRE(Setting_ALL.front() == Setting::Modern);
  REQUIRE(Setting_ALL.back() == Setting::VideoGame);
}

TEST_CASE("events::clothing_line carries the four steward lines") {
  REQUIRE(clothing_line(Setting::NoUnderwear) == "这个世界没有人穿内衣");
  REQUIRE(clothing_line(Setting::NoOuterwear) ==
          "这个世界的人只穿内衣、泳装、浴袍、浴巾或性感睡衣，不穿外衣");
  REQUIRE(clothing_line(Setting::LeafClothes) == "这个世界的衣服只有树叶做的");
  const auto nature = std::to_array<Setting>({
      Setting::Steppe,
      Setting::DrownedWorld,
      Setting::Frozen,
      Setting::Nature,
      Setting::Seaside,
      Setting::RemoteIsland,
      Setting::WildWest,
  });
  for (const Setting s : nature) {
    REQUIRE(clothing_line(s) == "她生活在大自然里：穿着耐用、方便干活，跟着天气和时令走");
  }
  for (const Setting s : Setting_ALL) {
    if (s != Setting::NoUnderwear && s != Setting::NoOuterwear && s != Setting::LeafClothes &&
        !std::ranges::contains(nature, s)) {
      REQUIRE(clothing_line(s) == std::nullopt);
    }
  }
}

TEST_CASE("events::a Setting converts to the Worlds of that world alone") {
  const Worlds modern;
  REQUIRE(modern == Worlds(Setting::Modern));
  REQUIRE(members_of(modern) == std::vector<Setting>{Setting::Modern});
  const Worlds shang = Setting::Shang;
  REQUIRE(members_of(shang) == std::vector<Setting>{Setting::Shang});
  REQUIRE(shang == worlds_of({Setting::Shang, Setting::Shang}));
  REQUIRE(shang != modern);
  REQUIRE(worlds_of({}) == modern);
  REQUIRE(members_of(worlds_of({Setting::Fantasy, Setting::Shang})).size() == 2);
  REQUIRE(worlds_of({Setting::Fantasy, Setting::Shang}) !=
          worlds_of({Setting::Shang, Setting::Fantasy}));
}

TEST_CASE("events::Worlds::from_card reads a string, an array, and nothing else") {
  const Json one = "shang";
  REQUIRE(Worlds::from_card(&one) == std::optional<Worlds>{Worlds(Setting::Shang)});
  const Json several = Json::array({"fantasy", 7, "no_such_world", "shang", "fantasy", nullptr});
  REQUIRE(Worlds::from_card(&several) == worlds_of({Setting::Fantasy, Setting::Shang}));
  REQUIRE(Worlds::from_card(nullptr) == std::nullopt);
  const Json unknown = "no_such_world";
  REQUIRE(Worlds::from_card(&unknown) == std::nullopt);
  const Json empty = Json::array();
  REQUIRE(Worlds::from_card(&empty) == std::nullopt);
  const Json none = nullptr;
  REQUIRE(Worlds::from_card(&none) == std::nullopt);
  const Json number = 3;
  REQUIRE(Worlds::from_card(&number) == std::nullopt);
  const Json object = Json::object({{"setting", "shang"}});
  REQUIRE(Worlds::from_card(&object) == std::nullopt);
}
