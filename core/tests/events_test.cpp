// SPDX-License-Identifier: MIT
#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"

#include "events_internal.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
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
