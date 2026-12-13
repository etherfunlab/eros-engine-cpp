// SPDX-License-Identifier: MIT
#include "eros/core/events.hpp"

#include "eros/core/cycle.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/numeric.hpp"
#include "eros/core/time.hpp"

#include "events_internal.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::core {

namespace {

constexpr auto EVENT_CATEGORY_WIRE = std::to_array<Wire<EventCategory>>({
    {EventCategory::Short, "short"},
    {EventCategory::Mid, "mid"},
    {EventCategory::Body, "body"},
    {EventCategory::Trip, "trip"},
});

constexpr auto EVENT_KIND_WIRE = std::to_array<Wire<EventKind>>({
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

// A category's weight in the first stage, and the hours before any of its kinds can start again.
struct CategoryRule {
  double weight;
  std::int64_t cooldown_hours;
};

CategoryRule category_rule(EventCategory category) {
  switch (category) {
  case EventCategory::Short:
    return CategoryRule{.weight = 5.0, .cooldown_hours = 0};
  case EventCategory::Mid:
    return CategoryRule{.weight = 4.0, .cooldown_hours = 0};
  case EventCategory::Body:
    return CategoryRule{.weight = 0.5, .cooldown_hours = 14 * DAY};
  case EventCategory::Trip:
    return CategoryRule{.weight = 0.5, .cooldown_hours = 7 * DAY};
  }
  throw std::logic_error("enumerator out of range");
}

// The lowest intimacy rung at which she confides an ex or a breakup.
constexpr std::uint8_t CONFIDE_MIN_RUNG = 2;
// The lowest intimacy rung at which she tells of sudden desire.
constexpr std::uint8_t DESIRE_MIN_RUNG = 3;
// How long after it ended a prior stays live.
constexpr std::int64_t FOLLOW_WINDOW_HOURS = 48;
// Hours after any offline kind started before any offline kind can start
// again (spec 2026-10-16-life-events-offline-and-scares-design.md §3.4): it
// bounds how often she goes silent.
constexpr std::int64_t OFFLINE_COOLDOWN_HOURS = 12;

} // namespace

void to_json(Json& j, EventCategory value) { enum_to_json(j, value, EVENT_CATEGORY_WIRE); }
void from_json(const Json& j, EventCategory& value) {
  enum_from_json(j, value, EVENT_CATEGORY_WIRE);
}

bool is_background(EventCategory self) {
  return self == EventCategory::Body || self == EventCategory::Trip;
}

void to_json(Json& j, EventKind value) { enum_to_json(j, value, EVENT_KIND_WIRE); }
void from_json(const Json& j, EventKind& value) { enum_from_json(j, value, EVENT_KIND_WIRE); }

std::vector<EventKind> kinds_in(Slot slot) {
  std::vector<EventKind> kinds;
  for (const EventKind k : EventKind_ALL) {
    if (eros::core::slot(k) == slot) {
      kinds.push_back(k);
    }
  }
  for (const EventKind k : EventKind_SPECIAL) {
    if (eros::core::slot(k) == slot) {
      kinds.push_back(k);
    }
  }
  return kinds;
}

std::string_view as_str(EventKind self) {
  switch (self) {
  case EventKind::PoliceEncounter:
    return "police_encounter";
  case EventKind::AnimalEncounter:
    return "animal_encounter";
  case EventKind::HitStranger:
    return "hit_stranger";
  case EventKind::HitSuperior:
    return "hit_superior";
  case EventKind::HitClient:
    return "hit_client";
  case EventKind::SuddenDesire:
    return "sudden_desire";
  case EventKind::Showering:
    return "showering";
  case EventKind::Bathing:
    return "bathing";
  case EventKind::OnTheWay:
    return "on_the_way";
  case EventKind::PeriodScare:
    return "period_scare";
  case EventKind::PregnancyScare:
    return "pregnancy_scare";
  case EventKind::GotBumped:
    return "got_bumped";
  case EventKind::WantQuarrel:
    return "want_quarrel";
  case EventKind::WantQuarrelStranger:
    return "want_quarrel_stranger";
  case EventKind::WantQuarrelSuperior:
    return "want_quarrel_superior";
  case EventKind::WantQuarrelClient:
    return "want_quarrel_client";
  case EventKind::ScoldedByStranger:
    return "scolded_by_stranger";
  case EventKind::ScoldedBySuperior:
    return "scolded_by_superior";
  case EventKind::ScoldedByClient:
    return "scolded_by_client";
  case EventKind::SawBag:
    return "saw_bag";
  case EventKind::SawClothes:
    return "saw_clothes";
  case EventKind::TempWork:
    return "temp_work";
  case EventKind::ExMessage:
    return "ex_message";
  case EventKind::GotHitByStranger:
    return "got_hit_by_stranger";
  case EventKind::GotHitBySuperior:
    return "got_hit_by_superior";
  case EventKind::GotHitByClient:
    return "got_hit_by_client";
  case EventKind::Breakup:
    return "breakup";
  case EventKind::WorkingOut:
    return "working_out";
  case EventKind::Reading:
    return "reading";
  case EventKind::Gaming:
    return "gaming";
  case EventKind::AwayFromPhone:
    return "away_from_phone";
  case EventKind::Unwell:
    return "unwell";
  case EventKind::Irritable:
    return "irritable";
  case EventKind::Busy:
    return "busy";
  case EventKind::InBattle:
    return "in_battle";
  case EventKind::Asleep:
    return "asleep";
  case EventKind::OutShopping:
    return "out_shopping";
  case EventKind::BrosGathering:
    return "bros_gathering";
  case EventKind::SisGathering:
    return "sis_gathering";
  case EventKind::OnTheRoad:
    return "on_the_road";
  case EventKind::WatchingShow:
    return "watching_show";
  case EventKind::HavingSex:
    return "having_sex";
  case EventKind::WantToGoOut:
    return "want_to_go_out";
  case EventKind::WantToGoHome:
    return "want_to_go_home";
  case EventKind::AdmiringScenery:
    return "admiring_scenery";
  case EventKind::AdmiringArt:
    return "admiring_art";
  case EventKind::TakingSelfie:
    return "taking_selfie";
  case EventKind::Sick:
    return "sick";
  case EventKind::Period:
    return "period";
  case EventKind::Hospitalized:
    return "hospitalized";
  case EventKind::PostSurgery:
    return "post_surgery";
  case EventKind::BusinessTrip:
    return "business_trip";
  case EventKind::ShortTrip:
    return "short_trip";
  case EventKind::LongTrip:
    return "long_trip";
  case EventKind::HometownVisit:
    return "hometown_visit";
  case EventKind::TakingSpace:
    return "taking_space";
  case EventKind::FellOut:
    return "fell_out";
  case EventKind::TakenAway:
    return "taken_away";
  case EventKind::TravelingTogether:
    return "traveling_together";
  case EventKind::Strip:
    return "strip";
  case EventKind::BirdEncounter:
    return "bird_encounter";
  case EventKind::ExWantsBack:
    return "ex_wants_back";
  case EventKind::WantToQuitJob:
    return "want_to_quit_job";
  case EventKind::PonderingLife:
    return "pondering_life";
  case EventKind::Streaking:
    return "streaking";
  case EventKind::WantToSeeSea:
    return "want_to_see_sea";
  case EventKind::WantHotSpring:
    return "want_hot_spring";
  case EventKind::WantSauna:
    return "want_sauna";
  case EventKind::BathingTogether:
    return "bathing_together";
  case EventKind::OnADate:
    return "on_a_date";
  case EventKind::GotLost:
    return "got_lost";
  case EventKind::Drinking:
    return "drinking";
  case EventKind::Smoking:
    return "smoking";
  case EventKind::SmokingWeed:
    return "smoking_weed";
  case EventKind::JustHaveSex:
    return "just_have_sex";
  case EventKind::Masturbating:
    return "masturbating";
  case EventKind::MissedRide:
    return "missed_ride";
  case EventKind::OnABoat:
    return "on_a_boat";
  case EventKind::OnACruise:
    return "on_a_cruise";
  case EventKind::OnABus:
    return "on_a_bus";
  case EventKind::OnATrain:
    return "on_a_train";
  case EventKind::OnAPlane:
    return "on_a_plane";
  case EventKind::Driving:
    return "driving";
  case EventKind::OnATaxi:
    return "on_a_taxi";
  case EventKind::OnACarriage:
    return "on_a_carriage";
  case EventKind::UsingToilet:
    return "using_toilet";
  case EventKind::Raining:
    return "raining";
  case EventKind::Snowing:
    return "snowing";
  case EventKind::Thundering:
    return "thundering";
  case EventKind::DoingMakeup:
    return "doing_makeup";
  case EventKind::ChangingClothes:
    return "changing_clothes";
  case EventKind::FlashOfInspiration:
    return "flash_of_inspiration";
  case EventKind::Creating:
    return "creating";
  case EventKind::WatchingTv:
    return "watching_tv";
  case EventKind::ListeningToRadio:
    return "listening_to_radio";
  case EventKind::ReadingNewspaper:
    return "reading_newspaper";
  case EventKind::WantToPlayWater:
    return "want_to_play_water";
  case EventKind::WantToSwim:
    return "want_to_swim";
  case EventKind::ShoweringTogether:
    return "showering_together";
  case EventKind::SaunaTogether:
    return "sauna_together";
  case EventKind::UsingToiletTogether:
    return "using_toilet_together";
  case EventKind::SmokingTogether:
    return "smoking_together";
  case EventKind::AsleepTogether:
    return "asleep_together";
  case EventKind::HavingSexTogether:
    return "having_sex_together";
  case EventKind::WalkingTogether:
    return "walking_together";
  case EventKind::SmokingWeedTogether:
    return "smoking_weed_together";
  case EventKind::JoggingTogether:
    return "jogging_together";
  case EventKind::YogaTogether:
    return "yoga_together";
  case EventKind::StargazingTogether:
    return "stargazing_together";
  case EventKind::HorseRidingTogether:
    return "horse_riding_together";
  case EventKind::StreakingTogether:
    return "streaking_together";
  case EventKind::DrinkingTogether:
    return "drinking_together";
  case EventKind::HotSpringTogether:
    return "hot_spring_together";
  case EventKind::FightingTogether:
    return "fighting_together";
  case EventKind::WorkingOutTogether:
    return "working_out_together";
  case EventKind::SwimmingTogether:
    return "swimming_together";
  case EventKind::ScubaDivingTogether:
    return "scuba_diving_together";
  case EventKind::SurfingTogether:
    return "surfing_together";
  case EventKind::WindsurfingTogether:
    return "windsurfing_together";
  case EventKind::CyclingTogether:
    return "cycling_together";
  case EventKind::HikingTogether:
    return "hiking_together";
  case EventKind::SkiingTogether:
    return "skiing_together";
  case EventKind::DancingTogether:
    return "dancing_together";
  case EventKind::AdventuringTogether:
    return "adventuring_together";
  case EventKind::PlayingWithFireTogether:
    return "playing_with_fire_together";
  case EventKind::SingingTogether:
    return "singing_together";
  case EventKind::SkinnyDippingTogether:
    return "skinny_dipping_together";
  case EventKind::FreeDivingTogether:
    return "free_diving_together";
  case EventKind::NakedSurfingTogether:
    return "naked_surfing_together";
  case EventKind::CommittingCrimeTogether:
    return "committing_crime_together";
  case EventKind::FishingTogether:
    return "fishing_together";
  case EventKind::NakedHorseRidingTogether:
    return "naked_horse_riding_together";
  case EventKind::NakedYogaTogether:
    return "naked_yoga_together";
  case EventKind::NakedHikingTogether:
    return "naked_hiking_together";
  case EventKind::NakedSkiingTogether:
    return "naked_skiing_together";
  case EventKind::NakedHotSpringTogether:
    return "naked_hot_spring_together";
  case EventKind::NakedDancingTogether:
    return "naked_dancing_together";
  case EventKind::MassagingTogether:
    return "massaging_together";
  case EventKind::NakedMassagingTogether:
    return "naked_massaging_together";
  case EventKind::CustomTogether:
    return "custom_together";
  case EventKind::DiscoTogether:
    return "disco_together";
  case EventKind::RockClimbingTogether:
    return "rock_climbing_together";
  case EventKind::EatingMushroomsTogether:
    return "eating_mushrooms_together";
  case EventKind::SunbathingTogether:
    return "sunbathing_together";
  case EventKind::HouseViewingTogether:
    return "house_viewing_together";
  case EventKind::EatingHotpotTogether:
    return "eating_hotpot_together";
  case EventKind::OnHighSpeedRailTogether:
    return "on_high_speed_rail_together";
  case EventKind::EatingTogether:
    return "eating_together";
  case EventKind::DrinkingMilkTeaTogether:
    return "drinking_milk_tea_together";
  case EventKind::CookingTogether:
    return "cooking_together";
  case EventKind::FormalDinnerTogether:
    return "formal_dinner_together";
  case EventKind::SparringTogether:
    return "sparring_together";
  case EventKind::QuarrelingTogether:
    return "quarreling_together";
  case EventKind::CarBuyingTogether:
    return "car_buying_together";
  case EventKind::CampingTogether:
    return "camping_together";
  case EventKind::BarbecuingTogether:
    return "barbecuing_together";
  case EventKind::HuntingTogether:
    return "hunting_together";
  case EventKind::FarmingTogether:
    return "farming_together";
  case EventKind::CatchingFishTogether:
    return "catching_fish_together";
  case EventKind::NakedCatchingFishTogether:
    return "naked_catching_fish_together";
  case EventKind::EatingSeafoodTogether:
    return "eating_seafood_together";
  }
  throw std::logic_error("enumerator out of range");
}

std::optional<EventKind> EventKind_parse(std::string_view s) {
  for (const EventKind k : EventKind_ALL) {
    if (as_str(k) == s) {
      return k;
    }
  }
  for (const EventKind k : EventKind_SPECIAL) {
    if (as_str(k) == s) {
      return k;
    }
  }
  return std::nullopt;
}

EventCategory category(EventKind self) {
  using enum EventKind;
  switch (self) {
  case PoliceEncounter:
  case AnimalEncounter:
  case HitStranger:
  case HitSuperior:
  case HitClient:
  case SuddenDesire:
  case Showering:
  case Bathing:
  case OnTheWay:
  case PeriodScare:
  case PregnancyScare:
  case GotBumped:
  case WantQuarrel:
  case WantQuarrelStranger:
  case WantQuarrelSuperior:
  case WantQuarrelClient:
  case ScoldedByStranger:
  case ScoldedBySuperior:
  case ScoldedByClient:
  case SawBag:
  case SawClothes:
  case AdmiringScenery:
  case AdmiringArt:
  case TakingSelfie:
  case Strip:
  case BirdEncounter:
  case ExWantsBack:
  case WantToQuitJob:
  case PonderingLife:
  case Streaking:
  case WantToSeeSea:
  case WantHotSpring:
  case WantSauna:
  case BathingTogether:
  case OnADate:
  case GotLost:
  case Drinking:
  case Smoking:
  case SmokingWeed:
  case JustHaveSex:
  case Masturbating:
  case MissedRide:
  case UsingToilet:
  case Raining:
  case Snowing:
  case Thundering:
  case DoingMakeup:
  case ChangingClothes:
  case FlashOfInspiration:
  case Creating:
  case WatchingTv:
  case ListeningToRadio:
  case ReadingNewspaper:
  case WantToPlayWater:
  case WantToSwim:
  case ShoweringTogether:
  case SaunaTogether:
  case UsingToiletTogether:
  case SmokingTogether:
  case HavingSexTogether:
  case WalkingTogether:
  case SmokingWeedTogether:
  case JoggingTogether:
  case YogaTogether:
  case StargazingTogether:
  case HorseRidingTogether:
  case StreakingTogether:
  case DrinkingTogether:
  case HotSpringTogether:
  case WorkingOutTogether:
  case SwimmingTogether:
  case ScubaDivingTogether:
  case SurfingTogether:
  case WindsurfingTogether:
  case CyclingTogether:
  case DancingTogether:
  case PlayingWithFireTogether:
  case SingingTogether:
  case SkinnyDippingTogether:
  case FreeDivingTogether:
  case NakedSurfingTogether:
  case CommittingCrimeTogether:
  case NakedHorseRidingTogether:
  case NakedYogaTogether:
  case NakedHotSpringTogether:
  case NakedDancingTogether:
  case MassagingTogether:
  case NakedMassagingTogether:
  case SunbathingTogether:
  case HouseViewingTogether:
  case EatingHotpotTogether:
  case EatingTogether:
  case DrinkingMilkTeaTogether:
  case CookingTogether:
  case SparringTogether:
  case QuarrelingTogether:
  case CarBuyingTogether:
  case BarbecuingTogether:
  case EatingSeafoodTogether:
  case CustomTogether:
    return EventCategory::Short;
  case AsleepTogether:
  case FightingTogether:
  case HikingTogether:
  case SkiingTogether:
  case AdventuringTogether:
  case FishingTogether:
  case NakedHikingTogether:
  case NakedSkiingTogether:
  case DiscoTogether:
  case RockClimbingTogether:
  case EatingMushroomsTogether:
  case OnHighSpeedRailTogether:
  case FormalDinnerTogether:
  case CampingTogether:
  case HuntingTogether:
  case FarmingTogether:
  case CatchingFishTogether:
  case NakedCatchingFishTogether:
  case TempWork:
  case ExMessage:
  case GotHitByStranger:
  case GotHitBySuperior:
  case GotHitByClient:
  case Breakup:
  case WorkingOut:
  case Reading:
  case Gaming:
  case AwayFromPhone:
  case Unwell:
  case Irritable:
  case Busy:
  case InBattle:
  case Asleep:
  case OutShopping:
  case BrosGathering:
  case SisGathering:
  case OnTheRoad:
  case WatchingShow:
  case HavingSex:
  case WantToGoOut:
  case WantToGoHome:
  case TakingSpace:
  case FellOut:
  case TakenAway:
  case OnABoat:
  case OnACruise:
  case OnABus:
  case OnATrain:
  case OnAPlane:
  case Driving:
  case OnATaxi:
  case OnACarriage:
    return EventCategory::Mid;
  case Sick:
  case Period:
  case Hospitalized:
  case PostSurgery:
    return EventCategory::Body;
  case BusinessTrip:
  case ShortTrip:
  case LongTrip:
  case HometownVisit:
  case TravelingTogether:
    return EventCategory::Trip;
  }
  throw std::logic_error("enumerator out of range");
}

bool is_background(EventKind self) { return is_background(category(self)); }

Slot slot(EventKind self) {
  if (self == EventKind::Period || self == EventKind::PeriodScare) {
    return Slot::Cycle;
  }
  if (is_background(self)) {
    return Slot::Background;
  }
  return Slot::Foreground;
}

bool speaks_emotionally(EventKind self) {
  using enum EventKind;
  switch (self) {
  case WantQuarrel:
  case WantQuarrelStranger:
  case WantQuarrelSuperior:
  case WantQuarrelClient:
  case ScoldedByStranger:
  case ScoldedBySuperior:
  case ScoldedByClient:
  case HitStranger:
  case HitSuperior:
  case HitClient:
  case GotHitByStranger:
  case GotHitBySuperior:
  case GotHitByClient:
  case GotBumped:
  case PoliceEncounter:
  case ExWantsBack:
  case Irritable:
  case WantToQuitJob:
  case Unwell:
  case Sick:
  case Period:
  case SuddenDesire:
  case Drinking:
  case SmokingWeed:
  case JustHaveSex:
    return true;
  default:
    return false;
  }
}

bool is_photo(EventKind self) {
  return self == EventKind::TakingSelfie || self == EventKind::Strip;
}

std::optional<ActionGroup> together_group(EventKind self) {
  using enum EventKind;
  switch (self) {
  case HavingSexTogether:
    return ActionGroup::Sex;
  case ShoweringTogether:
  case BathingTogether:
  case StreakingTogether:
  case SkinnyDippingTogether:
  case FreeDivingTogether:
  case NakedSurfingTogether:
  case NakedHorseRidingTogether:
  case NakedYogaTogether:
  case NakedHikingTogether:
  case NakedSkiingTogether:
  case NakedHotSpringTogether:
  case NakedDancingTogether:
  case NakedMassagingTogether:
  case NakedCatchingFishTogether:
    return ActionGroup::Nude;
  case AdventuringTogether:
  case CommittingCrimeTogether:
  case PlayingWithFireTogether:
  case FightingTogether:
  case UsingToiletTogether:
  case SmokingWeedTogether:
  case ScubaDivingTogether:
  case SurfingTogether:
  case WindsurfingTogether:
  case SkiingTogether:
  case DiscoTogether:
  case RockClimbingTogether:
  case EatingMushroomsTogether:
  case SparringTogether:
  case HuntingTogether:
    return ActionGroup::Thrill;
  case WalkingTogether:
  case JoggingTogether:
  case YogaTogether:
  case StargazingTogether:
  case HorseRidingTogether:
  case DrinkingTogether:
  case SmokingTogether:
  case AsleepTogether:
  case WorkingOutTogether:
  case SwimmingTogether:
  case CyclingTogether:
  case HikingTogether:
  case FishingTogether:
  case DancingTogether:
  case SingingTogether:
  case HotSpringTogether:
  case SaunaTogether:
  case MassagingTogether:
  case CustomTogether:
  case SunbathingTogether:
  case HouseViewingTogether:
  case EatingHotpotTogether:
  case OnHighSpeedRailTogether:
  case EatingTogether:
  case DrinkingMilkTeaTogether:
  case CookingTogether:
  case FormalDinnerTogether:
  case QuarrelingTogether:
  case CarBuyingTogether:
  case CampingTogether:
  case BarbecuingTogether:
  case FarmingTogether:
  case CatchingFishTogether:
  case EatingSeafoodTogether:
    return ActionGroup::General;
  default:
    return std::nullopt;
  }
}

bool is_wet(EventKind self) {
  using enum EventKind;
  switch (self) {
  case SwimmingTogether:
  case ScubaDivingTogether:
  case SurfingTogether:
  case WindsurfingTogether:
  case HotSpringTogether:
  case SaunaTogether:
  case ShoweringTogether:
  case BathingTogether:
  case SkinnyDippingTogether:
  case FreeDivingTogether:
  case NakedSurfingTogether:
  case NakedHotSpringTogether:
    return true;
  default:
    return false;
  }
}

std::optional<EventKind> clothed_counterpart(EventKind self) {
  using enum EventKind;
  switch (self) {
  case StreakingTogether:
    return JoggingTogether;
  case NakedHikingTogether:
    return HikingTogether;
  case NakedSkiingTogether:
    return SkiingTogether;
  case SkinnyDippingTogether:
    return SwimmingTogether;
  case FreeDivingTogether:
    return ScubaDivingTogether;
  case NakedSurfingTogether:
    return SurfingTogether;
  case NakedHotSpringTogether:
    return HotSpringTogether;
  case NakedYogaTogether:
    return YogaTogether;
  case NakedHorseRidingTogether:
    return HorseRidingTogether;
  case NakedDancingTogether:
    return DancingTogether;
  case NakedMassagingTogether:
    return MassagingTogether;
  case NakedCatchingFishTogether:
    return CatchingFishTogether;
  default:
    return std::nullopt;
  }
}

bool has_naturism_counterpart(EventKind self) {
  return std::ranges::any_of(EventKind_SPECIAL,
                             [self](EventKind k) { return clothed_counterpart(k) == self; });
}

std::optional<Undress> undressed_by_fkk(EventKind self, bool fkk, bool romance_compatible) {
  if (!fkk) {
    return std::nullopt;
  }
  const std::optional<ActionGroup> group = together_group(self);
  if (!group) {
    return std::nullopt;
  }
  if (*group == ActionGroup::Nude || *group == ActionGroup::Sex) {
    return std::nullopt;
  }
  if (has_naturism_counterpart(self)) {
    return romance_compatible ? std::optional<Undress>{Undress::Half} : std::nullopt;
  }
  return Undress::Naked;
}

bool is_shared(EventKind self) {
  return self == EventKind::TravelingTogether || self == EventKind::OnADate ||
         together_group(self).has_value();
}

bool may_be_offline(EventKind self) {
  using enum EventKind;
  switch (self) {
  case AwayFromPhone:
  case Busy:
  case InBattle:
  case Asleep:
  case OutShopping:
  case BrosGathering:
  case SisGathering:
  case HavingSex:
  case TakingSpace:
  case TakenAway:
    return true;
  default:
    return false;
  }
}

bool is_false_alarm(EventKind self) {
  return self == EventKind::PeriodScare || self == EventKind::PregnancyScare;
}

Place place(EventKind self) {
  using enum EventKind;
  switch (self) {
  case PoliceEncounter:
  case AnimalEncounter:
  case OnTheWay:
  case GotBumped:
  case AdmiringScenery:
  case BirdEncounter:
  case WantToSeeSea:
  case WantHotSpring:
  case WantToPlayWater:
  case GotLost:
  case MissedRide:
  case OnTheRoad:
  case WantToGoOut:
  case OnABoat:
  case OnACruise:
  case OnABus:
  case OnATrain:
  case OnAPlane:
  case Driving:
  case OnATaxi:
  case OnACarriage:
  case WantQuarrelStranger:
  case ScoldedByStranger:
  case HitStranger:
  case GotHitByStranger:
    return Place::Outdoor;
  case Showering:
  case Bathing:
  case AdmiringArt:
  case WantSauna:
  case Reading:
  case Gaming:
  case WantToGoHome:
  case UsingToilet:
  case WantQuarrelSuperior:
  case WantQuarrelClient:
  case ScoldedBySuperior:
  case ScoldedByClient:
  case HitSuperior:
  case HitClient:
  case GotHitBySuperior:
  case GotHitByClient:
  case DoingMakeup:
  case ChangingClothes:
  case Creating:
  case WatchingTv:
    return Place::Indoor;
  default:
    return Place::Neutral;
  }
}

std::optional<Undress> dressing_undress(EventKind self, Taste decorum) {
  switch (self) {
  case EventKind::ChangingClothes:
    return Undress::Half;
  case EventKind::DoingMakeup:
    return decorum != Taste::Love ? std::optional<Undress>{Undress::Half} : std::nullopt;
  default:
    return std::nullopt;
  }
}

bool is_offline(EventKind self, const PersonaTraits& persona) {
  if (self == EventKind::OutShopping) {
    return persona.female;
  }
  return may_be_offline(self);
}

bool fits(EventKind self, const Worlds& worlds) {
  bool exists = true;
  switch (self) {
  case EventKind::Strip:
  case EventKind::Streaking:
  case EventKind::ChangingClothes:
  case EventKind::SawClothes:
    exists = worlds.has_clothes();
    break;
  case EventKind::FightingTogether:
    exists = worlds.has_weapons();
    break;
  default:
    break;
  }
  return exists && (!std::ranges::contains(WORLD_BOUND, self) || worlds.has_bound(self));
}

Rule rule(EventKind kind) {
  using enum EventKind;
  switch (kind) {
  case PoliceEncounter:
    return Rule{.weight = 1.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Minutes(30)}};
  case AnimalEncounter:
    return Rule{.weight = 3.0, .cooldown_hours = 12, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case HitStranger:
  case HitSuperior:
  case HitClient:
    return Rule{
        .weight = 1.0 / 6.0,
        .cooldown_hours = 14 * DAY,
        .lasts = Lasts{Lasts::Hours(1, 1)},
    };
  case SuddenDesire:
    return Rule{.weight = 2.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case Showering:
    return Rule{.weight = 2.0, .cooldown_hours = 12, .lasts = Lasts{Lasts::Minutes(30)}};
  case Bathing:
    return Rule{.weight = 1.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case OnTheWay:
    return Rule{.weight = 2.0, .cooldown_hours = 12, .lasts = Lasts{Lasts::Minutes(30)}};
    // The `Lasts` of `period` and `period_scare` only bound `lookback()`: `draw` sets their real
    // length from the cycle (spec 2026-11-24-period-cycle-design.md §5, §6). A scare starts at most
    // three days before its due moment and ends at most three after.
  case PeriodScare:
    return Rule{.weight = 0.5, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(DAY, 6 * DAY)}};
  case PregnancyScare:
    return Rule{.weight = 0.5, .cooldown_hours = 60 * DAY, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case GotBumped:
    return Rule{.weight = 1.0, .cooldown_hours = 72, .lasts = Lasts{Lasts::Minutes(30)}};
  case WantQuarrel:
  case WantQuarrelStranger:
  case WantQuarrelSuperior:
  case WantQuarrelClient:
    return Rule{.weight = 0.25, .cooldown_hours = 48, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case ScoldedByStranger:
  case ScoldedBySuperior:
  case ScoldedByClient:
    return Rule{.weight = 1.0 / 3.0, .cooldown_hours = 72, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case SawBag:
  case SawClothes:
    return Rule{.weight = 2.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case AdmiringScenery:
    return Rule{.weight = 2.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case AdmiringArt:
    return Rule{.weight = 1.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case TakingSelfie:
    return Rule{.weight = 2.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Minutes(30)}};
  case TempWork:
    return Rule{.weight = 3.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Hours(4, 4)}};
  case ExMessage:
    return Rule{.weight = 1.0, .cooldown_hours = 72, .lasts = Lasts{Lasts::Hours(3, 3)}};
  case GotHitByStranger:
  case GotHitBySuperior:
  case GotHitByClient:
    return Rule{
        .weight = 1.0 / 6.0,
        .cooldown_hours = 14 * DAY,
        .lasts = Lasts{Lasts::Hours(4, 4)},
    };
  case Breakup:
    return Rule{.weight = 0.5, .cooldown_hours = 30 * DAY, .lasts = Lasts{Lasts::Hours(4, 4)}};
  case WorkingOut:
    return Rule{.weight = 2.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Hours(1, 2)}};
  case Reading:
    return Rule{.weight = 2.0, .cooldown_hours = 12, .lasts = Lasts{Lasts::Hours(1, 3)}};
  case Gaming:
    return Rule{.weight = 2.0, .cooldown_hours = 12, .lasts = Lasts{Lasts::Hours(2, 4)}};
  case AwayFromPhone:
    return Rule{.weight = 1.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Hours(1, 3)}};
  case Unwell:
    return Rule{.weight = 1.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Hours(1, 4)}};
  case Irritable:
    return Rule{.weight = 1.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Hours(2, 4)}};
  case Busy:
    return Rule{.weight = 2.0, .cooldown_hours = 12, .lasts = Lasts{Lasts::Hours(1, 3)}};
  case InBattle:
    return Rule{.weight = 1.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Hours(2, 4)}};
  case Asleep:
    return Rule{.weight = 2.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Hours(1, 4)}};
  case OutShopping:
    return Rule{.weight = 2.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Hours(2, 4)}};
  case BrosGathering:
  case SisGathering:
    return Rule{.weight = 1.0, .cooldown_hours = 72, .lasts = Lasts{Lasts::Hours(2, 4)}};
  case OnTheRoad:
    return Rule{.weight = 2.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Hours(2, 4)}};
  case WatchingShow:
    return Rule{.weight = 1.0, .cooldown_hours = 72, .lasts = Lasts{Lasts::Hours(2, 3)}};
  case HavingSex:
    return Rule{.weight = 1.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Hours(1, 2)}};
  case WantToGoOut:
  case WantToGoHome:
    return Rule{.weight = 1.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Hours(1, 3)}};
  case Sick:
    return Rule{
        .weight = 3.0,
        .cooldown_hours = 14 * DAY,
        .lasts = Lasts{Lasts::Hours(DAY, 3 * DAY)},
    };
  case Period:
    return Rule{
        .weight = 3.0,
        .cooldown_hours = 28 * DAY,
        .lasts = Lasts{Lasts::Hours(DAY, 5 * DAY)},
    };
  case Hospitalized:
    return Rule{
        .weight = 0.5,
        .cooldown_hours = 60 * DAY,
        .lasts = Lasts{Lasts::Hours(2 * DAY, 5 * DAY)},
    };
  case PostSurgery:
    return Rule{
        .weight = 0.5,
        .cooldown_hours = 90 * DAY,
        .lasts = Lasts{Lasts::Hours(3 * DAY, 7 * DAY)},
    };
  case BusinessTrip:
    return Rule{.weight = 3.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(DAY, DAY)}};
  case ShortTrip:
    return Rule{.weight = 2.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(2 * DAY, 2 * DAY)}};
  case LongTrip:
    return Rule{.weight = 1.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(3 * DAY, 7 * DAY)}};
  case HometownVisit:
    return Rule{.weight = 1.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(3 * DAY, 3 * DAY)}};
  case TakingSpace:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(12, 24)}};
  case FellOut:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case TakenAway:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(12, 12)}};
  case TravelingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(2 * DAY, 3 * DAY)}};
  case Strip:
    return Rule{.weight = 1.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Minutes(30)}};
  case BirdEncounter:
    return Rule{.weight = 2.0, .cooldown_hours = 12, .lasts = Lasts{Lasts::Minutes(30)}};
  case ExWantsBack:
    return Rule{.weight = 0.5, .cooldown_hours = 30 * DAY, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case WantToQuitJob:
    return Rule{.weight = 1.0, .cooldown_hours = 7 * DAY, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case PonderingLife:
    return Rule{.weight = 2.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case Streaking:
    return Rule{.weight = 0.5, .cooldown_hours = 30 * DAY, .lasts = Lasts{Lasts::Minutes(30)}};
  case WantToSeeSea:
    return Rule{.weight = 2.0, .cooldown_hours = 72, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case WantHotSpring:
  case WantSauna:
    return Rule{.weight = 1.0, .cooldown_hours = 72, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case BathingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Minutes(30)}};
    // Never drawn: the activity sets its own end.
  case OnADate:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 4)}};
  case GotLost:
    return Rule{.weight = 3.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case Drinking:
  case Smoking:
  case SmokingWeed:
    return Rule{.weight = 2.0, .cooldown_hours = 12, .lasts = Lasts{Lasts::Minutes(30)}};
  case JustHaveSex:
    return Rule{.weight = 1.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Minutes(30)}};
  case Masturbating:
    return Rule{.weight = 1.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Minutes(30)}};
  case MissedRide:
    return Rule{.weight = 3.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case OnABoat:
    return Rule{.weight = 1.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Hours(1, 2)}};
  case OnACruise:
  case OnABus:
  case OnATrain:
  case OnAPlane:
    return Rule{.weight = 1.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Hours(2, 4)}};
  case Driving:
    return Rule{.weight = 1.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Hours(1, 3)}};
  case OnATaxi:
    return Rule{.weight = 1.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case OnACarriage:
    return Rule{.weight = 1.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Hours(1, 3)}};
  case UsingToilet:
    return Rule{.weight = 1.0, .cooldown_hours = 12, .lasts = Lasts{Lasts::Minutes(30)}};
  case Raining:
    return Rule{.weight = 2.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case Snowing:
    return Rule{.weight = 1.0, .cooldown_hours = 48, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case Thundering:
  case DoingMakeup:
    return Rule{.weight = 2.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Minutes(30)}};
  case ChangingClothes:
    return Rule{.weight = 2.0, .cooldown_hours = 12, .lasts = Lasts{Lasts::Minutes(30)}};
  case FlashOfInspiration:
    return Rule{.weight = 2.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Minutes(30)}};
  case Creating:
    return Rule{.weight = 2.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case WatchingTv:
    return Rule{.weight = 2.0, .cooldown_hours = 12, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case ListeningToRadio:
    return Rule{.weight = 2.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Minutes(30)}};
  case ReadingNewspaper:
    return Rule{.weight = 1.0, .cooldown_hours = 24, .lasts = Lasts{Lasts::Minutes(30)}};
  case WantToPlayWater:
  case WantToSwim:
    return Rule{.weight = 1.0, .cooldown_hours = 72, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case ShoweringTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Minutes(30)}};
  case SaunaTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case UsingToiletTogether:
  case SmokingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Minutes(30)}};
  case AsleepTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 4)}};
  case HavingSexTogether:
  case WalkingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case SmokingWeedTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Minutes(30)}};
  case JoggingTogether:
  case YogaTogether:
  case StargazingTogether:
  case HorseRidingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case StreakingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Minutes(30)}};
  case DrinkingTogether:
  case HotSpringTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case FightingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 2)}};
  case WorkingOutTogether:
  case SwimmingTogether:
  case ScubaDivingTogether:
  case SurfingTogether:
  case WindsurfingTogether:
  case CyclingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case HikingTogether:
  case SkiingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(2, 3)}};
  case DancingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case AdventuringTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(2, 3)}};
  case PlayingWithFireTogether:
  case SingingTogether:
  case SkinnyDippingTogether:
  case FreeDivingTogether:
  case NakedSurfingTogether:
  case CommittingCrimeTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case FishingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(2, 3)}};
  case NakedHorseRidingTogether:
  case NakedYogaTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case NakedHikingTogether:
  case NakedSkiingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(2, 3)}};
  case NakedHotSpringTogether:
  case NakedDancingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case MassagingTogether:
  case NakedMassagingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Minutes(30)}};
  case CustomTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case DiscoTogether:
  case RockClimbingTogether:
  case EatingMushroomsTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(2, 3)}};
  case SunbathingTogether:
  case HouseViewingTogether:
  case EatingHotpotTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case OnHighSpeedRailTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(2, 3)}};
  case EatingTogether:
  case DrinkingMilkTeaTogether:
  case CookingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case FormalDinnerTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(2, 3)}};
  case SparringTogether:
  case QuarrelingTogether:
  case CarBuyingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case CampingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(2, 3)}};
  case BarbecuingTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 1)}};
  case HuntingTogether:
  case FarmingTogether:
  case CatchingFishTogether:
  case NakedCatchingFishTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(2, 3)}};
  case EatingSeafoodTogether:
    return Rule{.weight = 0.0, .cooldown_hours = 0, .lasts = Lasts{Lasts::Hours(1, 1)}};
  }
  throw std::logic_error("enumerator out of range");
}

namespace {

// A `&'static [EventKind]` literal: one array per distinct list, as Rust's rvalue static promotion
// makes it.
template <EventKind... Ks> std::span<const EventKind> kinds() {
  static constexpr std::array<EventKind, sizeof...(Ks)> LIST{Ks...};
  return LIST;
}

// `matches!(k, A | B | ...)`.
bool one_of(EventKind k, std::initializer_list<EventKind> set) {
  return std::ranges::contains(set, k);
}

constexpr auto SETTING_WIRE = std::to_array<Wire<Setting>>({
    {Setting::Modern, "modern"},
    {Setting::Fantasy, "fantasy"},
    {Setting::Cyberpunk, "cyberpunk"},
    {Setting::Wasteland, "wasteland"},
    {Setting::Steampunk, "steampunk"},
    {Setting::Digital, "digital"},
    {Setting::MonsterTrainer, "monster_trainer"},
    {Setting::Ancient, "ancient"},
    {Setting::Medieval, "medieval"},
    {Setting::Renaissance, "renaissance"},
    {Setting::AgeOfDiscovery, "age_of_discovery"},
    {Setting::IndustrialRevolution, "industrial_revolution"},
    {Setting::Mmorpg, "mmorpg"},
    {Setting::Steppe, "steppe"},
    {Setting::AncientRome, "ancient_rome"},
    {Setting::AncientGreece, "ancient_greece"},
    {Setting::AncientEgypt, "ancient_egypt"},
    {Setting::Paleolithic, "paleolithic"},
    {Setting::Shang, "shang"},
    {Setting::Space, "space"},
    {Setting::CommunistUtopia, "communist_utopia"},
    {Setting::Dream, "dream"},
    {Setting::WartimeSpy, "wartime_spy"},
    {Setting::Unclothed, "unclothed"},
    {Setting::BattleMaidens, "battle_maidens"},
    {Setting::WizardSchool, "wizard_school"},
    {Setting::Technocracy, "technocracy"},
    {Setting::Upheaval, "upheaval"},
    {Setting::Rebuilding, "rebuilding"},
    {Setting::AlienArrival, "alien_arrival"},
    {Setting::DawnOfCreation, "dawn_of_creation"},
    {Setting::DrownedWorld, "drowned_world"},
    {Setting::UncannyPowers, "uncanny_powers"},
    {Setting::Artists, "artists"},
    {Setting::Philosophers, "philosophers"},
    {Setting::Economists, "economists"},
    {Setting::DarkAge, "dark_age"},
    {Setting::EternalNight, "eternal_night"},
    {Setting::EternalDay, "eternal_day"},
    {Setting::Frozen, "frozen"},
    {Setting::Rainforest, "rainforest"},
    {Setting::Harmony, "harmony"},
    {Setting::Outbreak, "outbreak"},
    {Setting::SurvivalCrisis, "survival_crisis"},
    {Setting::BodyCult, "body_cult"},
    {Setting::LastTrain, "last_train"},
    {Setting::BoomYears, "boom_years"},
    {Setting::ArabianNights, "arabian_nights"},
    {Setting::GreatDepression, "great_depression"},
    {Setting::CrimeCity, "crime_city"},
    {Setting::BeastfolkTown, "beastfolk_town"},
    {Setting::NinjaVillage, "ninja_village"},
    {Setting::FairyTale, "fairy_tale"},
    {Setting::Vikings, "vikings"},
    {Setting::Vedic, "vedic"},
    {Setting::Mesopotamia, "mesopotamia"},
    {Setting::DinosaurAge, "dinosaur_age"},
    {Setting::Atlantis, "atlantis"},
    {Setting::SlaveFeudal, "slave_feudal"},
    {Setting::SilkRoad, "silk_road"},
    {Setting::Mesoamerica, "mesoamerica"},
    {Setting::LandOfTheDead, "land_of_the_dead"},
    {Setting::Atompunk, "atompunk"},
    {Setting::DeepSpace, "deep_space"},
    {Setting::MechaWar, "mecha_war"},
    {Setting::Nature, "nature"},
    {Setting::Seaside, "seaside"},
    {Setting::RemoteIsland, "remote_island"},
    {Setting::WildWest, "wild_west"},
    {Setting::PoliceState, "police_state"},
    {Setting::PenguinRule, "penguin_rule"},
    {Setting::TimeCurrency, "time_currency"},
    {Setting::Drinkers, "drinkers"},
    {Setting::ErosFirst, "eros_first"},
    {Setting::NoUnderwear, "no_underwear"},
    {Setting::NoOuterwear, "no_outerwear"},
    {Setting::LeafClothes, "leaf_clothes"},
    {Setting::NoFirearms, "no_firearms"},
    {Setting::AlwaysRaining, "always_raining"},
    {Setting::NoToilets, "no_toilets"},
    {Setting::Undersea, "undersea"},
    {Setting::VideoGame, "video_game"},
});

// The bound kinds this world has beyond its class's base (§2.3).
std::span<const EventKind> adds(Setting self) {
  using enum EventKind;
  static constexpr std::array<EventKind, 9> RENAISSANCE{
      WatchingShow, BusinessTrip, TempWork,    WantToQuitJob,        SawBag,
      SawClothes,   OutShopping,  AdmiringArt, HouseViewingTogether,
  };
  static constexpr std::array<EventKind, 10> CLASSICAL{
      WatchingShow, BusinessTrip, TempWork,    WantToQuitJob,        SawBag,
      SawClothes,   OutShopping,  AdmiringArt, HouseViewingTogether, Showering,
  };
  switch (self) {
  case Setting::IndustrialRevolution:
  case Setting::Upheaval:
  case Setting::GreatDepression:
    return kinds<OnACarriage>();
  case Setting::WartimeSpy:
  case Setting::UncannyPowers:
  case Setting::Outbreak:
  case Setting::LastTrain:
  case Setting::CrimeCity:
  case Setting::WildWest:
  case Setting::DrownedWorld:
  case Setting::Frozen:
    return kinds<FightingTogether>();
  case Setting::MonsterTrainer:
    return kinds<OnTheRoad, FightingTogether>();
  case Setting::Ancient:
  case Setting::Medieval:
  case Setting::Harmony:
  case Setting::FairyTale:
  case Setting::Vedic:
  case Setting::SlaveFeudal:
  case Setting::Mesoamerica:
  case Setting::LandOfTheDead:
    return kinds<WatchingShow>();
  case Setting::Shang:
    return kinds<WatchingShow, Showering>();
  case Setting::Renaissance:
  case Setting::AgeOfDiscovery:
  case Setting::SilkRoad:
    return RENAISSANCE;
  case Setting::AncientRome:
  case Setting::AncientGreece:
  case Setting::AncientEgypt:
  case Setting::BodyCult:
  case Setting::ArabianNights:
  case Setting::Mesopotamia:
  case Setting::Atlantis:
    return CLASSICAL;
  case Setting::Mmorpg:
    return kinds<WatchingShow, SawBag, SawClothes, OutShopping>();
  case Setting::WizardSchool:
    return kinds<OnATrain, WatchingShow, SawBag, SawClothes, OutShopping, Showering>();
  case Setting::Wasteland:
    return kinds<Driving, OnTheRoad, FightingTogether, ListeningToRadio>();
  case Setting::Space:
  case Setting::DeepSpace:
  case Setting::MechaWar:
    return kinds<TakingSelfie, Gaming, OnABus, OnATaxi, OnAPlane, Driving, DiscoTogether,
                 OnHighSpeedRailTogether, FightingTogether, WatchingTv, ListeningToRadio>();
  case Setting::Steampunk:
    return kinds<ReadingNewspaper>();
  case Setting::Atompunk:
    return kinds<WatchingTv, ListeningToRadio, ReadingNewspaper>();
  default:
    return {};
  }
}

// The bound kinds of its class's base this world lacks (§2.3).
std::span<const EventKind> removes(Setting self) {
  using enum EventKind;
  switch (self) {
  case Setting::IndustrialRevolution:
    return kinds<TakingSelfie, Gaming, OnABus, OnATaxi, OnAPlane, Driving, DiscoTogether,
                 OnHighSpeedRailTogether, WatchingTv, ListeningToRadio>();
  case Setting::WartimeSpy:
  case Setting::Upheaval:
  case Setting::Rebuilding:
  case Setting::GreatDepression:
    return kinds<TakingSelfie, Gaming, DiscoTogether, OnHighSpeedRailTogether, WatchingTv>();
  case Setting::BoomYears:
    return kinds<TakingSelfie>();
  case Setting::CommunistUtopia:
    return kinds<PoliceEncounter, SawBag, SawClothes, OutShopping, HouseViewingTogether,
                 WantToQuitJob, CarBuyingTogether>();
  case Setting::MonsterTrainer:
    return kinds<OnAPlane>();
  case Setting::Unclothed:
    return kinds<SawClothes>();
  case Setting::Paleolithic:
  case Setting::Space:
  case Setting::DawnOfCreation:
  case Setting::Rainforest:
  case Setting::DinosaurAge:
  case Setting::DeepSpace:
  case Setting::MechaWar:
    return kinds<OnACarriage>();
  case Setting::Atlantis:
    return kinds<FightingTogether>();
  case Setting::RemoteIsland:
    return kinds<OnAPlane, OnATrain, BusinessTrip, OnACarriage>();
  case Setting::WildWest:
    return kinds<TakingSelfie, Gaming, OnABus, OnATaxi, OnAPlane, Driving, WatchingTv,
                 ListeningToRadio>();
  case Setting::Wasteland:
    return kinds<PoliceEncounter, Showering, WatchingShow, BusinessTrip, Hospitalized, PostSurgery,
                 TempWork, WantToQuitJob, OnACruise, OnATrain, SawBag, SawClothes, OutShopping,
                 AdmiringArt, HouseViewingTogether, OnACarriage>();
  case Setting::Frozen:
    return kinds<PoliceEncounter, Showering, TakingSelfie, Gaming, WatchingShow, BusinessTrip,
                 Hospitalized, PostSurgery, TempWork, WantToQuitJob, OnACruise, OnABus, OnATaxi,
                 OnATrain, OnAPlane, SawBag, SawClothes, OutShopping, OnACarriage, WatchingTv,
                 ReadingNewspaper>();
  case Setting::DrownedWorld:
    return kinds<PoliceEncounter, Showering, TakingSelfie, Gaming, WatchingShow, BusinessTrip,
                 Hospitalized, PostSurgery, TempWork, WantToQuitJob, OnABus, OnATaxi, OnATrain,
                 OnAPlane, Driving, SawBag, SawClothes, OutShopping, CyclingTogether, OnTheRoad,
                 OnACarriage, CarBuyingTogether, WatchingTv, ListeningToRadio, ReadingNewspaper>();
  case Setting::LastTrain:
    return kinds<BusinessTrip, OnACruise, SawBag, SawClothes, OutShopping, AdmiringArt,
                 CyclingTogether, HouseViewingTogether, OnACarriage, CarBuyingTogether>();
  case Setting::Digital:
    return kinds<Hospitalized, PostSurgery, OnACruise, OnABus, OnATaxi, OnAPlane, SawBag,
                 SawClothes, OutShopping, AdmiringArt, CyclingTogether, HouseViewingTogether>();
  default:
    return {};
  }
}

} // namespace

std::optional<Health> Health_parse(std::string_view s) {
  if (s == "weak") {
    return Health::Weak;
  }
  if (s == "normal") {
    return Health::Normal;
  }
  if (s == "strong") {
    return Health::Strong;
  }
  return std::nullopt;
}

bool has_clothes(Setting self) { return self != Setting::Unclothed; }

bool has_toilets(Setting self) { return self != Setting::NoToilets; }

bool has_firearms(Setting self) { return self != Setting::NoFirearms && has_weapons(self); }

bool has_weapons(Setting self) { return self != Setting::Atlantis; }

std::optional<std::string_view> clothing_line(Setting self) {
  switch (self) {
  case Setting::NoUnderwear:
    return "这个世界没有人穿内衣";
  case Setting::NoOuterwear:
    return "这个世界的人只穿内衣、泳装、浴袍、浴巾或性感睡衣，不穿外衣";
  case Setting::LeafClothes:
    return "这个世界的衣服只有树叶做的";
  default:
    if (class_(self) == WorldClass::Nature) {
      return "她生活在大自然里：穿着耐用、方便干活，跟着天气和时令走";
    }
    return std::nullopt;
  }
}

bool wears(Setting self, WearStyle style) {
  using enum WearStyle;
  switch (self) {
  case Setting::NoUnderwear:
    return style != Underwear && style != Lingerie;
  case Setting::NoOuterwear:
    return style == Underwear || style == Lingerie || style == SexyPajamas || style == Swimsuit ||
           style == Bathrobe || style == Towel;
  case Setting::LeafClothes:
    return style == Leaves || style == Leaf;
  default:
    return true;
  }
}

bool is_premise(Setting self) {
  switch (self) {
  case Setting::Unclothed:
  case Setting::Technocracy:
  case Setting::AlienArrival:
  case Setting::Artists:
  case Setting::Philosophers:
  case Setting::Economists:
  case Setting::EternalNight:
  case Setting::EternalDay:
  case Setting::SurvivalCrisis:
  case Setting::PoliceState:
  case Setting::PenguinRule:
  case Setting::TimeCurrency:
  case Setting::Drinkers:
  case Setting::ErosFirst:
  case Setting::NoUnderwear:
  case Setting::NoOuterwear:
  case Setting::LeafClothes:
  case Setting::NoFirearms:
  case Setting::AlwaysRaining:
  case Setting::Ancient:
  case Setting::Nature:
  case Setting::UncannyPowers:
  case Setting::CrimeCity:
  case Setting::NoToilets:
  case Setting::Undersea:
    return true;
  default:
    return false;
  }
}

std::optional<bool> hygienic(Setting self, std::optional<bool> card) {
  if (card) {
    return card;
  }
  return self == Setting::Outbreak ? std::optional<bool>{true} : std::nullopt;
}

bool loves_money(Setting self, std::optional<bool> card) {
  return card.value_or(self == Setting::BoomYears);
}

Taste risky(Setting self, Taste card) {
  if (card == Taste::Neutral && self == Setting::CrimeCity) {
    return Taste::Love;
  }
  return card;
}

bool loves_stealing(Setting self, std::optional<bool> card) {
  return card.value_or(self == Setting::CrimeCity);
}

std::optional<bool> alcoholic(Setting self, std::optional<bool> card) {
  if (card) {
    return card;
  }
  return self == Setting::Drinkers ? std::optional<bool>{true} : std::nullopt;
}

std::optional<bool> sex_addict(Setting self, std::optional<bool> card) {
  if (card) {
    return card;
  }
  return self == Setting::ErosFirst ? std::optional<bool>{true} : std::nullopt;
}

WorldClass class_(Setting self) {
  switch (self) {
  case Setting::Modern:
  case Setting::MonsterTrainer:
  case Setting::IndustrialRevolution:
  case Setting::CommunistUtopia:
  case Setting::Dream:
  case Setting::WartimeSpy:
  case Setting::Unclothed:
  case Setting::Technocracy:
  case Setting::Upheaval:
  case Setting::Rebuilding:
  case Setting::AlienArrival:
  case Setting::UncannyPowers:
  case Setting::Artists:
  case Setting::Philosophers:
  case Setting::Economists:
  case Setting::EternalNight:
  case Setting::EternalDay:
  case Setting::Outbreak:
  case Setting::SurvivalCrisis:
  case Setting::BoomYears:
  case Setting::GreatDepression:
  case Setting::CrimeCity:
  case Setting::BeastfolkTown:
  case Setting::PoliceState:
  case Setting::PenguinRule:
  case Setting::TimeCurrency:
  case Setting::Drinkers:
  case Setting::ErosFirst:
  case Setting::NoUnderwear:
  case Setting::NoOuterwear:
  case Setting::LeafClothes:
  case Setting::NoFirearms:
  case Setting::AlwaysRaining:
  case Setting::NoToilets:
  case Setting::Undersea:
    return WorldClass::Modern;
  case Setting::Fantasy:
  case Setting::Ancient:
  case Setting::Medieval:
  case Setting::Renaissance:
  case Setting::AgeOfDiscovery:
  case Setting::Mmorpg:
  case Setting::AncientRome:
  case Setting::AncientGreece:
  case Setting::AncientEgypt:
  case Setting::Paleolithic:
  case Setting::Shang:
  case Setting::BattleMaidens:
  case Setting::WizardSchool:
  case Setting::DawnOfCreation:
  case Setting::DarkAge:
  case Setting::Rainforest:
  case Setting::Harmony:
  case Setting::BodyCult:
  case Setting::ArabianNights:
  case Setting::NinjaVillage:
  case Setting::FairyTale:
  case Setting::Vikings:
  case Setting::Vedic:
  case Setting::Mesopotamia:
  case Setting::DinosaurAge:
  case Setting::Atlantis:
  case Setting::SlaveFeudal:
  case Setting::SilkRoad:
  case Setting::Mesoamerica:
  case Setting::LandOfTheDead:
    return WorldClass::Fantasy;
  case Setting::Wasteland:
  case Setting::Steampunk:
  case Setting::Space:
  case Setting::LastTrain:
  case Setting::Atompunk:
  case Setting::DeepSpace:
  case Setting::MechaWar:
    return WorldClass::Scifi;
  case Setting::Cyberpunk:
  case Setting::Digital:
  case Setting::VideoGame:
    return WorldClass::Cyber;
  case Setting::Steppe:
  case Setting::DrownedWorld:
  case Setting::Frozen:
  case Setting::Nature:
  case Setting::Seaside:
  case Setting::RemoteIsland:
  case Setting::WildWest:
    return WorldClass::Nature;
  }
  throw std::logic_error("enumerator out of range");
}

bool has_bound(Setting self, EventKind kind) {
  if (self == Setting::Dream) {
    return std::ranges::contains(WORLD_BOUND, kind);
  }
  return (std::ranges::contains(base(class_(self)), kind) ||
          std::ranges::contains(adds(self), kind)) &&
         !std::ranges::contains(removes(self), kind);
}

std::span<const EventKind> base(WorldClass self) {
  using enum EventKind;
  switch (self) {
  case WorldClass::Modern:
    return kinds<PoliceEncounter, Showering, TakingSelfie, Gaming, WatchingShow, BusinessTrip,
                 Hospitalized, PostSurgery, TempWork, WantToQuitJob, OnACruise, OnABus, OnATaxi,
                 OnATrain, OnAPlane, Driving, SawBag, SawClothes, OutShopping, AdmiringArt,
                 CyclingTogether, DiscoTogether, HouseViewingTogether, OnHighSpeedRailTogether,
                 CarBuyingTogether, WatchingTv, ListeningToRadio, ReadingNewspaper>();
  case WorldClass::Fantasy:
    return kinds<OnTheRoad, OnACarriage, FightingTogether>();
  case WorldClass::Scifi:
    return kinds<PoliceEncounter, Showering, WatchingShow, BusinessTrip, Hospitalized, PostSurgery,
                 TempWork, WantToQuitJob, OnACruise, OnATrain, SawBag, SawClothes, OutShopping,
                 AdmiringArt, CyclingTogether, HouseViewingTogether, OnACarriage,
                 CarBuyingTogether>();
  case WorldClass::Cyber:
    return kinds<PoliceEncounter, Showering, TakingSelfie, Gaming, WatchingShow, BusinessTrip,
                 Hospitalized, PostSurgery, TempWork, WantToQuitJob, OnACruise, OnABus, OnATaxi,
                 OnATrain, OnAPlane, Driving, SawBag, SawClothes, OutShopping, AdmiringArt,
                 CyclingTogether, DiscoTogether, HouseViewingTogether, OnHighSpeedRailTogether,
                 FightingTogether, CarBuyingTogether, WatchingTv, ListeningToRadio>();
  case WorldClass::Nature:
    return kinds<PoliceEncounter, Showering, TakingSelfie, Gaming, WatchingShow, BusinessTrip,
                 Hospitalized, PostSurgery, TempWork, WantToQuitJob, OnACruise, OnABus, OnATaxi,
                 OnATrain, OnAPlane, Driving, SawBag, SawClothes, OutShopping, CyclingTogether,
                 OnTheRoad, OnACarriage, CarBuyingTogether, WatchingTv, ListeningToRadio,
                 ReadingNewspaper>();
  }
  throw std::logic_error("enumerator out of range");
}

std::optional<Setting> Setting_parse(std::string_view s) {
  for (const Wire<Setting>& entry : SETTING_WIRE) {
    if (entry.second == s) {
      return entry.first;
    }
  }
  return std::nullopt;
}

Worlds Worlds::of(std::span<const Setting> settings) {
  Worlds worlds;
  worlds.members_.fill(settings.empty() ? Setting_default() : settings.front());
  worlds.len_ = 0;
  std::size_t places = 0;
  std::size_t premises = 0;
  for (const Setting setting : settings) {
    if (worlds.contains(setting)) {
      continue;
    }
    std::size_t& count = is_premise(setting) ? premises : places;
    const std::size_t cap = is_premise(setting) ? PREMISES : PLACES;
    if (count < cap) {
      ++count;
      worlds.members_[worlds.len_] = setting;
      ++worlds.len_;
    }
  }
  worlds.len_ = std::max<std::size_t>(worlds.len_, 1);
  return worlds;
}

std::optional<Worlds> Worlds::from_card(const Value* setting) {
  if (setting == nullptr) {
    return std::nullopt;
  }
  std::vector<Setting> named;
  if (setting->is_string()) {
    if (const std::optional<Setting> parsed =
            Setting_parse(setting->get_ref<const std::string&>())) {
      named.push_back(*parsed);
    }
  } else if (setting->is_array()) {
    for (const Value& key : *setting) {
      if (!key.is_string()) {
        continue;
      }
      if (const std::optional<Setting> parsed = Setting_parse(key.get_ref<const std::string&>())) {
        named.push_back(*parsed);
      }
    }
  }
  if (named.empty()) {
    return std::nullopt;
  }
  return Worlds::of(named);
}

std::span<const Setting> Worlds::members() const {
  return std::span<const Setting>(members_).first(len_);
}

bool Worlds::contains(Setting setting) const { return std::ranges::contains(members(), setting); }

bool Worlds::has_clothes() const {
  return std::ranges::all_of(members(), [](Setting s) { return eros::core::has_clothes(s); });
}

bool Worlds::has_toilets() const {
  return std::ranges::all_of(members(), [](Setting s) { return eros::core::has_toilets(s); });
}

bool Worlds::has_firearms() const {
  return std::ranges::all_of(members(), [](Setting s) { return eros::core::has_firearms(s); });
}

bool Worlds::has_weapons() const {
  return std::ranges::all_of(members(), [](Setting s) { return eros::core::has_weapons(s); });
}

std::vector<std::string_view> Worlds::clothing_lines() const {
  std::vector<std::string_view> lines;
  for (const Setting s : members()) {
    const std::optional<std::string_view> line = clothing_line(s);
    if (line && !std::ranges::contains(lines, *line)) {
      lines.push_back(*line);
    }
  }
  return lines;
}

bool Worlds::wears(WearStyle style) const {
  return std::ranges::all_of(members(), [style](Setting s) { return eros::core::wears(s, style); });
}

bool Worlds::lives_off_the_land() const {
  return std::ranges::any_of(members(), [](Setting s) { return class_(s) == WorldClass::Nature; });
}

std::optional<bool> Worlds::hygienic(std::optional<bool> card) const {
  if (card) {
    return card;
  }
  for (const Setting s : members()) {
    if (const std::optional<bool> read = eros::core::hygienic(s, std::nullopt)) {
      return read;
    }
  }
  return std::nullopt;
}

bool Worlds::loves_money(std::optional<bool> card) const {
  return std::ranges::any_of(members(),
                             [card](Setting s) { return eros::core::loves_money(s, card); });
}

Taste Worlds::risky(Taste card) const {
  for (const Setting s : members()) {
    const Taste read = eros::core::risky(s, card);
    if (read != card) {
      return read;
    }
  }
  return card;
}

bool Worlds::loves_stealing(std::optional<bool> card) const {
  return std::ranges::any_of(members(),
                             [card](Setting s) { return eros::core::loves_stealing(s, card); });
}

std::optional<bool> Worlds::alcoholic(std::optional<bool> card) const {
  if (card) {
    return card;
  }
  for (const Setting s : members()) {
    if (const std::optional<bool> read = eros::core::alcoholic(s, std::nullopt)) {
      return read;
    }
  }
  return std::nullopt;
}

std::optional<bool> Worlds::sex_addict(std::optional<bool> card) const {
  if (card) {
    return card;
  }
  for (const Setting s : members()) {
    if (const std::optional<bool> read = eros::core::sex_addict(s, std::nullopt)) {
      return read;
    }
  }
  return std::nullopt;
}

bool Worlds::has_bound(EventKind kind) const {
  const std::span<const Setting> all = members();
  if (all.size() == 1) {
    return eros::core::has_bound(all.front(), kind);
  }
  const bool fights = kind == EventKind::FightingTogether &&
                      (contains(Setting::UncannyPowers) || contains(Setting::CrimeCity));
  const auto is_place = [](Setting s) { return !is_premise(s); };
  if (std::ranges::none_of(all, is_place)) {
    Setting lister = Setting::Modern;
    for (const Setting s : {Setting::Ancient, Setting::Nature}) {
      if (contains(s)) {
        lister = s;
        break;
      }
    }
    return fights || eros::core::has_bound(lister, kind);
  }
  return fights || std::ranges::any_of(all, [kind, &is_place](Setting s) {
           return is_place(s) && eros::core::has_bound(s, kind);
         });
}

std::optional<Employment> Employment_parse(std::string_view s) {
  if (s == "free") {
    return Employment::Free;
  }
  if (s == "part_time") {
    return Employment::PartTime;
  }
  if (s == "full_time") {
    return Employment::FullTime;
  }
  return std::nullopt;
}

std::optional<Taste> Taste_parse(std::string_view s) {
  if (s == "love") {
    return Taste::Love;
  }
  if (s == "neutral") {
    return Taste::Neutral;
  }
  if (s == "dislike") {
    return Taste::Dislike;
  }
  return std::nullopt;
}

std::optional<Outdoorsy> Outdoorsy_parse(std::string_view s) {
  if (s == "outdoor") {
    return Outdoorsy::Outdoor;
  }
  if (s == "neutral") {
    return Outdoorsy::Neutral;
  }
  if (s == "indoor") {
    return Outdoorsy::Indoor;
  }
  return std::nullopt;
}

std::optional<Health> PersonaTraits::cycle_health() const {
  return period ? std::optional<Health>{health} : std::nullopt;
}

bool passes_gate(EventKind kind, std::uint8_t rung, const PersonaTraits& persona,
                 bool romance_compatible) {
  using enum EventKind;
  switch (kind) {
  case Strip:
  case Streaking:
    return rung >= DESIRE_MIN_RUNG && romance_compatible;
  case ExMessage:
  case Breakup:
  case ExWantsBack:
    return rung >= CONFIDE_MIN_RUNG;
  case SuddenDesire:
  case JustHaveSex:
    return rung >= DESIRE_MIN_RUNG;
  case HavingSex:
    return persona.sex_addict == true;
  case Masturbating:
    return persona.sex_addict == true && rung >= DESIRE_MIN_RUNG;
  case Drinking:
    return persona.habits.alcoholic == true;
  case Smoking:
    return persona.habits.smoking == true;
  case SmokingWeed:
    return persona.habits.drug == true;
  case WantToQuitJob:
    return persona.employed != Employment::Free;
  case SawBag:
  case SawClothes:
  case DoingMakeup:
  case ChangingClothes:
    return persona.female;
  case Period:
    return persona.period;
  case PeriodScare:
    return persona.period && rung >= CONFIDE_MIN_RUNG;
  case PregnancyScare:
    return persona.female && !persona.machine && rung >= DESIRE_MIN_RUNG;
  case UsingToilet:
    return !persona.machine && persona.setting.has_toilets();
  // Under the sea there is no weather, and no sea to go and see (spec
  // 2026-12-13-five-accessories-shoes-six-card-keys-two-worlds-windsurf-
  // five-life-events-served-model-and-card-v1-7-3-design.md §7).
  case Raining:
  case Snowing:
  case Thundering:
  case WantToSeeSea:
    return !persona.setting.contains(Setting::Undersea);
  case Gaming:
    return persona.gamer != false;
  default:
    return true;
  }
}

double needs_factor(EventKind kind, const Needs* needs) {
  using enum EventKind;
  if (needs == nullptr) {
    return 1.0;
  }
  const Needs& n = *needs;
  switch (kind) {
  case ExMessage:
    if (n.emotional == NeedLevel::High) {
      return 3.0;
    }
    break;
  case AnimalEncounter:
  case Irritable:
  case WantQuarrel:
  case WantQuarrelStranger:
  case WantQuarrelSuperior:
  case WantQuarrelClient:
    if (n.emotional == NeedLevel::High) {
      return 2.0;
    }
    break;
  case WantToGoOut:
    if (n.outing == NeedLevel::High) {
      return 3.0;
    }
    break;
  case WantToSeeSea:
    if (n.outing == NeedLevel::High) {
      return 2.0;
    }
    break;
  case WantToGoHome:
    if (n.outing == NeedLevel::Low) {
      return 3.0;
    }
    break;
  default:
    break;
  }
  return 1.0;
}

double indulgence_factor(EventKind kind, const Needs* needs) {
  using enum EventKind;
  if (needs == nullptr) {
    return 1.0;
  }
  switch (kind) {
  case WantToGoOut:
  case Irritable:
    if (needs->indulgence == NeedLevel::High) {
      return 2.0;
    }
    break;
  case Drinking:
  case Smoking:
  case SmokingWeed:
    if (needs->indulgence == NeedLevel::High) {
      return 3.0;
    }
    break;
  default:
    break;
  }
  return 1.0;
}

namespace {

// How the persona's settings scale a category in the first stage.
double category_factor(EventCategory category, const PersonaTraits& persona) {
  switch (category) {
  case EventCategory::Body:
    switch (persona.health) {
    case Health::Weak:
      return 2.0;
    case Health::Normal:
      return 1.0;
    case Health::Strong:
      return 0.5;
    }
    throw std::logic_error("enumerator out of range");
  case EventCategory::Trip:
    return persona.prefer_trip ? PREFERENCE_FACTOR : 1.0;
  default:
    return 1.0;
  }
}

} // namespace

double preference_factor(EventKind kind, const PersonaTraits& persona) {
  if (category(kind) == EventCategory::Mid && std::ranges::contains(persona.prefer_events, kind)) {
    return PREFERENCE_FACTOR;
  }
  return 1.0;
}

bool follows(EventKind prior, EventKind kind) {
  using enum EventKind;
  // One `(priors, kinds)` pattern of the `matches!`.
  const auto pattern = [prior, kind](std::initializer_list<EventKind> priors,
                                     std::initializer_list<EventKind> followers) {
    return one_of(prior, priors) && one_of(kind, followers);
  };
  return pattern({ExMessage, SuddenDesire, Strip}, {HavingSex, JustHaveSex}) ||
         pattern({SuddenDesire}, {Strip, Masturbating}) || pattern({Sick}, {PeriodScare}) ||
         pattern({HavingSex, JustHaveSex, HavingSexTogether}, {PregnancyScare}) ||
         pattern({BusinessTrip}, {OnTheWay, Busy, TempWork}) ||
         pattern({ShortTrip, LongTrip, HometownVisit, TravelingTogether},
                 {OnTheRoad, AdmiringScenery, TakingSelfie}) ||
         pattern({HometownVisit}, {BrosGathering, SisGathering}) ||
         pattern({Hospitalized, PostSurgery},
                 {Reading, Gaming, WatchingTv, ListeningToRadio, ReadingNewspaper}) ||
         pattern({Period}, {Irritable, Unwell}) ||
         pattern(
             {
                 Breakup,
                 WantQuarrel,
                 WantQuarrelStranger,
                 WantQuarrelSuperior,
                 WantQuarrelClient,
                 ScoldedByStranger,
                 ScoldedBySuperior,
                 ScoldedByClient,
                 InBattle,
             },
             {Irritable}) ||
         pattern({GotHitByStranger, GotHitBySuperior, GotHitByClient, GotBumped}, {Unwell}) ||
         pattern({WorkingOut}, {Showering, Bathing}) ||
         pattern({ExMessage, Breakup}, {ExWantsBack}) ||
         pattern({ScoldedBySuperior, ScoldedByClient, TempWork}, {WantToQuitJob}) ||
         pattern(
             {
                 Breakup,
                 WantQuarrel,
                 WantQuarrelStranger,
                 WantQuarrelSuperior,
                 WantQuarrelClient,
                 WantToQuitJob,
             },
             {PonderingLife}) ||
         pattern({PonderingLife}, {WantToSeeSea}) || pattern({Raining}, {Thundering}) ||
         pattern({FlashOfInspiration}, {Creating});
}

namespace {

// How long after rain ends thunder can still be drawn (spec 2026-12-09-
// world-classes-six-together-actions-leaf-makeup-thunder-design.md §7).
constexpr std::int64_t THUNDER_WINDOW_MINUTES = 60;

// Whether rain has just ended: her newest event, of any kind, is `raining`,
// and it ended no more than `THUNDER_WINDOW_MINUTES` before `now` (§7).
bool just_rained(std::span<const PastEvent> history, Timestamp now) {
  // `max_by_key` keeps the last of several equally new events.
  const PastEvent* newest = nullptr;
  for (const PastEvent& e : history) {
    if (newest == nullptr || e.started_at >= newest->started_at) {
      newest = &e;
    }
  }
  return newest != nullptr && newest->kind == EventKind::Raining && newest->ends_at <= now &&
         now - newest->ends_at <= std::chrono::minutes(THUNDER_WINDOW_MINUTES);
}

} // namespace

double follow_factor(EventKind kind, std::span<const PastEvent> history,
                     const PastEvent* latest_period, Timestamp now) {
  const Timestamp since = now - std::chrono::hours(FOLLOW_WINDOW_HOURS);
  std::vector<EventKind> live;
  const auto push_if_live = [&](const PastEvent& e) {
    if (e.ends_at > since && follows(e.kind, kind)) {
      live.push_back(e.kind);
    }
  };
  for (const PastEvent& e : history) {
    push_if_live(e);
  }
  if (latest_period != nullptr) {
    push_if_live(*latest_period);
  }
  std::ranges::sort(live, {}, [](EventKind k) { return as_str(k); });
  live.erase(std::ranges::unique(live).begin(), live.end());
  return std::pow(FOLLOW_FACTOR, static_cast<double>(live.size()));
}

double prior_factor(EventKind kind, const PersonaTraits& persona, bool ever_had_sex) {
  switch (kind) {
  case EventKind::HavingSex:
  case EventKind::JustHaveSex:
    if (persona.is_virgin && !ever_had_sex) {
      return UNLIKELY_FACTOR;
    }
    break;
  case EventKind::PregnancyScare:
    if (!ever_had_sex) {
      return UNLIKELY_FACTOR;
    }
    break;
  default:
    break;
  }
  return 1.0;
}

namespace {

// Whether `history` holds a kind of `EventKind_SEX` that started at or after `since`.
bool had_sex_since(std::span<const PastEvent> history, Timestamp since) {
  return std::ranges::any_of(history, [since](const PastEvent& e) {
    return std::ranges::contains(EventKind_SEX, e.kind) && e.started_at >= since;
  });
}

// `FOLLOW_FACTOR`, once, for `period_scare` when any kind of sex started
// since `window` opened, the three days before her next period is due (spec
// 2026-11-24-period-cycle-design.md §6); 1 for every other kind, and without
// a window.
double sex_before_period_factor(EventKind kind, std::span<const PastEvent> history,
                                std::optional<Timestamp> window) {
  if (window && kind == EventKind::PeriodScare && had_sex_since(history, *window)) {
    return FOLLOW_FACTOR;
  }
  return 1.0;
}

// How `homesick` steers a trip within its category (spec §5): home three
// times or a third as likely, and leisure trips a third as likely for a
// persona whose home is her base. `business_trip` is work and untouched.
double homesick_factor(EventKind kind, const PersonaTraits& persona) {
  using enum EventKind;
  if (kind == HometownVisit && persona.homesick == true) {
    return PREFERENCE_FACTOR;
  }
  if ((kind == HometownVisit && persona.homesick == false) ||
      ((kind == ShortTrip || kind == LongTrip) && persona.homesick == true)) {
    return 1.0 / PREFERENCE_FACTOR;
  }
  return 1.0;
}

} // namespace

double sex_addict_factor(EventKind kind, const PersonaTraits& persona) {
  using enum EventKind;
  if (kind == SuddenDesire || kind == Strip || kind == Streaking || kind == JustHaveSex) {
    if (persona.sex_addict == true) {
      return PREFERENCE_FACTOR;
    }
    if (persona.sex_addict == false) {
      return 1.0 / PREFERENCE_FACTOR;
    }
  }
  return 1.0;
}

double hygienic_factor(EventKind kind, const PersonaTraits& persona) {
  using enum EventKind;
  if (kind == Showering || kind == Bathing || kind == WantHotSpring || kind == WantSauna) {
    if (persona.hygienic == true) {
      return PREFERENCE_FACTOR;
    }
    if (persona.hygienic == false) {
      return 1.0 / PREFERENCE_FACTOR;
    }
  }
  return 1.0;
}

double lucky_factor(EventKind kind, const PersonaTraits& persona) {
  using enum EventKind;
  if (kind == GotBumped || kind == GotLost || kind == MissedRide) {
    if (persona.lucky == true) {
      return 1.0 / PREFERENCE_FACTOR;
    }
    if (persona.lucky == false) {
      return PREFERENCE_FACTOR;
    }
  }
  return 1.0;
}

double world_factor(EventKind kind, const PersonaTraits& persona) {
  using enum EventKind;
  const Worlds worlds = persona.setting;
  bool weighs = false;
  switch (kind) {
  case Raining:
    weighs = worlds.contains(Setting::AlwaysRaining);
    break;
  case FlashOfInspiration:
  case Creating:
    weighs = worlds.contains(Setting::Artists);
    break;
  default:
    break;
  }
  return weighs ? PREFERENCE_FACTOR : 1.0;
}

double employed_factor(EventKind kind, const PersonaTraits& persona) {
  using enum EventKind;
  const bool work = one_of(kind, {
                                     TempWork,
                                     BusinessTrip,
                                     WantQuarrelSuperior,
                                     WantQuarrelClient,
                                     ScoldedBySuperior,
                                     ScoldedByClient,
                                     HitSuperior,
                                     HitClient,
                                     GotHitBySuperior,
                                     GotHitByClient,
                                 });
  if (work && persona.employed == Employment::Free) {
    return 1.0 / PREFERENCE_FACTOR;
  }
  if (work && persona.employed == Employment::FullTime) {
    return PREFERENCE_FACTOR;
  }
  return 1.0;
}

double moody_factor(EventKind kind, const PersonaTraits& persona) {
  using enum EventKind;
  const bool conflict = one_of(kind, {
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
                                     });
  if (conflict && persona.moody == true) {
    return PREFERENCE_FACTOR;
  }
  if (conflict && persona.moody == false) {
    return 1.0 / PREFERENCE_FACTOR;
  }
  return 1.0;
}

double outdoorsy_factor(EventKind kind, const PersonaTraits& persona) {
  const Place at = place(kind);
  if ((persona.outdoorsy == Outdoorsy::Outdoor && at == Place::Outdoor) ||
      (persona.outdoorsy == Outdoorsy::Indoor && at == Place::Indoor)) {
    return PREFERENCE_FACTOR;
  }
  if ((persona.outdoorsy == Outdoorsy::Outdoor && at == Place::Indoor) ||
      (persona.outdoorsy == Outdoorsy::Indoor && at == Place::Outdoor)) {
    return 1.0 / PREFERENCE_FACTOR;
  }
  return 1.0;
}

double trait_factor(EventKind kind, const PersonaTraits& persona) {
  using enum EventKind;
  const auto taste = [](Taste t) {
    switch (t) {
    case Taste::Love:
      return PREFERENCE_FACTOR;
    case Taste::Dislike:
      return 1.0 / PREFERENCE_FACTOR;
    case Taste::Neutral:
      return 1.0;
    }
    throw std::logic_error("enumerator out of range");
  };
  switch (kind) {
  case Reading:
    return taste(persona.reading);
  case TakingSelfie:
    if (persona.narcissistic) {
      return PREFERENCE_FACTOR;
    }
    break;
  case Gaming:
    if (persona.gamer == true) {
      return PREFERENCE_FACTOR;
    }
    break;
  case AnimalEncounter:
    if (persona.animal_lover) {
      return PREFERENCE_FACTOR;
    }
    break;
  case BirdEncounter:
    if (persona.bird_lover) {
      return PREFERENCE_FACTOR;
    }
    break;
  case WantHotSpring:
  case WantSauna:
    if (persona.fear_heat) {
      return 1.0 / PREFERENCE_FACTOR;
    }
    break;
  case WantToSeeSea:
  case OnABoat:
  case OnACruise:
    return taste(persona.sea_activities);
  case WantToPlayWater:
  case WantToSwim:
    return taste(persona.water);
  case WatchingTv:
    return taste(persona.tv);
  case ListeningToRadio:
    return taste(persona.radio);
  case PoliceEncounter:
    if (persona.loves_stealing) {
      return PREFERENCE_FACTOR;
    }
    break;
  default:
    break;
  }
  return 1.0;
}

std::optional<std::span<const EventKind>> needs_background(EventKind kind) {
  using enum EventKind;
  switch (kind) {
  case GotLost:
  case OnACruise:
    return kinds<ShortTrip, LongTrip, HometownVisit, TravelingTogether>();
  case MissedRide:
  case OnTheWay:
  case OnTheRoad:
  case OnABoat:
  case OnABus:
  case OnATrain:
  case OnAPlane:
  case Driving:
  case OnATaxi:
  case OnACarriage:
    return kinds<BusinessTrip, ShortTrip, LongTrip, HometownVisit, TravelingTogether>();
  default:
    return std::nullopt;
  }
}

bool rules_out(EventKind background, EventKind kind) {
  using enum EventKind;
  switch (background) {
  case Hospitalized:
  case PostSurgery:
    return one_of(kind,
                  {
                      TempWork,          PoliceEncounter,  AnimalEncounter, WantQuarrelStranger,
                      ScoldedByStranger, HitStranger,      HitSuperior,     HitClient,
                      GotHitByStranger,  GotHitBySuperior, GotHitByClient,  WorkingOut,
                      OnTheWay,          InBattle,         GotBumped,       SawBag,
                      SawClothes,        OutShopping,      BrosGathering,   SisGathering,
                      AdmiringScenery,   AdmiringArt,      WatchingShow,    OnTheRoad,
                      HavingSex,         BirdEncounter,    Streaking,       GotLost,
                      Drinking,          Smoking,          SmokingWeed,     JustHaveSex,
                  });
  case Period:
    return is_false_alarm(kind);
  // She is with the user: nothing takes her out of reach.
  case TravelingTogether:
    return may_be_offline(kind) || kind == JustHaveSex;
  default:
    return false;
  }
}

namespace {

// One entry by cumulative weight; a roll of exactly 1.0 (or float residue)
// lands on the last entry.
template <class T>
std::optional<T> pick(std::span<const std::pair<T, double>> weighted, double roll) {
  double total = 0.0;
  for (const auto& entry : weighted) {
    total += entry.second;
  }
  if (total <= 0.0) {
    return std::nullopt;
  }
  double target = std::clamp(roll, 0.0, 1.0) * total;
  for (const auto& [item, weight] : weighted) {
    if (target < weight) {
      return item;
    }
    target -= weight;
  }
  return weighted.back().first;
}

} // namespace

std::optional<Drawn> draw(const DrawInput& input, Rolls rolls) {
  const PersonaTraits& persona = *input.persona;
  const auto under_way = [&input](const PastEvent& e) { return e.ends_at > input.now; };
  if (std::ranges::any_of(input.history, [&under_way](const PastEvent& e) {
        return under_way(e) && slot(e.kind) == Slot::Foreground;
      })) {
    return std::nullopt;
  }
  // A persona with no period has no cycle, whatever rows her instance holds.
  const CycleRows cycle = persona.period ? input.cycle : CycleRows{};
  const Health health = persona.health;
  const std::optional<PastEvent> cycle_state = state(cycle, health, input.now);
  const bool on_period = cycle_state && cycle_state->kind == EventKind::Period;
  const std::optional<PastEvent> latest_period =
      eros::core::latest_period(cycle, health, input.now);
  // Her next due moment, and the window before it that a scare can start in.
  std::optional<Timestamp> due;
  if (cycle.period) {
    due = next_due(cycle.period->started_at, input.now);
  }
  std::optional<Timestamp> window;
  if (due) {
    window = *due - std::chrono::days(SCARE_WINDOW_DAYS);
  }
  const bool scare_allowed = !cycle_state && window && input.now >= *window;
  std::optional<EventKind> background;
  for (const PastEvent& e : input.history) {
    if (under_way(e) && slot(e.kind) == Slot::Background) {
      background = e.kind;
      break;
    }
  }
  const auto cooling = [&input](Timestamp started_at, std::int64_t hours) {
    return started_at + std::chrono::hours(hours) > input.now;
  };
  const auto any_history = [&input](const auto& pred) {
    return std::ranges::any_of(input.history, pred);
  };
  std::vector<EventKind> eligible;
  for (const EventKind k : EventKind_ALL) {
    if (!std::ranges::contains(input.allowed, k)) {
      continue;
    }
    if (!passes_gate(k, input.intimacy_rung, persona, input.romance_compatible)) {
      continue;
    }
    if (!fits(k, persona.setting)) {
      continue;
    }
    bool wanted = true;
    switch (k) {
    case EventKind::Period:
      wanted = !cycle.period;
      break;
    case EventKind::PeriodScare:
      wanted = scare_allowed;
      break;
    case EventKind::Snowing:
      wanted = (input.month == 12 || input.month == 1 || input.month == 2) &&
               !persona.setting.contains(Setting::AlwaysRaining);
      break;
    case EventKind::Thundering:
      wanted = just_rained(input.history, input.now);
      break;
    default:
      break;
    }
    if (!wanted) {
      continue;
    }
    if (any_history([&](const PastEvent& e) {
          return e.kind == k && cooling(e.started_at, rule(k).cooldown_hours);
        })) {
      continue;
    }
    const EventCategory c = category(k);
    if (any_history([&](const PastEvent& e) {
          return category(e.kind) == c && cooling(e.started_at, category_rule(c).cooldown_hours);
        })) {
      continue;
    }
    if (is_offline(k, persona) && any_history([&](const PastEvent& e) {
          return is_offline(e.kind, persona) && cooling(e.started_at, OFFLINE_COOLDOWN_HOURS);
        })) {
      continue;
    }
    const bool kept_out = (background || on_period) && is_background(k);
    const bool ruled_out =
        (background && rules_out(*background, k)) || (on_period && rules_out(EventKind::Period, k));
    if (kept_out || ruled_out) {
      continue;
    }
    if (const auto during = needs_background(k)) {
      if (!std::ranges::any_of(input.history, [&](const PastEvent& e) {
            return under_way(e) && std::ranges::contains(*during, e.kind);
          })) {
        continue;
      }
    }
    eligible.push_back(k);
  }
  std::vector<std::pair<EventCategory, double>> categories;
  for (const EventCategory c : EventCategory_ALL) {
    if (std::ranges::any_of(eligible, [c](EventKind k) { return category(k) == c; })) {
      categories.emplace_back(c, category_rule(c).weight * category_factor(c, persona));
    }
  }
  const std::optional<EventCategory> picked_category =
      pick<EventCategory>(categories, rolls.category);
  if (!picked_category) {
    return std::nullopt;
  }
  const EventCategory category = *picked_category;
  const Needs* const needs = input.needs ? &*input.needs : nullptr;
  const PastEvent* const latest = latest_period ? &*latest_period : nullptr;
  std::vector<std::pair<EventKind, double>> kinds;
  for (const EventKind k : eligible) {
    if (eros::core::category(k) != category) {
      continue;
    }
    const double weight =
        rule(k).weight * needs_factor(k, needs) * indulgence_factor(k, needs) *
        preference_factor(k, persona) * follow_factor(k, input.history, latest, input.now) *
        prior_factor(k, persona, input.ever_had_sex) * homesick_factor(k, persona) *
        sex_addict_factor(k, persona) * hygienic_factor(k, persona) * lucky_factor(k, persona) *
        world_factor(k, persona) * employed_factor(k, persona) * moody_factor(k, persona) *
        outdoorsy_factor(k, persona) * trait_factor(k, persona) *
        sex_before_period_factor(k, input.history, window);
    kinds.emplace_back(k, weight);
  }
  const std::optional<EventKind> picked = pick<EventKind>(kinds, rolls.kind);
  if (!picked) {
    return std::nullopt;
  }
  const EventKind kind = *picked;
  Duration lasts{};
  if (kind == EventKind::Period) {
    lasts = std::chrono::days(period_days(health));
  } else if (kind == EventKind::PeriodScare && due) {
    lasts = scare_ends(*due, rolls.duration) - input.now;
  } else {
    lasts = eros::core::lasts(kind, rolls.duration);
  }
  return Drawn{.kind = kind, .lasts = lasts};
}

Duration lasts(EventKind kind, double roll) {
  const Rule r = rule(kind);
  if (const auto* minutes = std::get_if<Lasts::Minutes>(&r.lasts.value)) {
    return std::chrono::minutes(minutes->_0);
  }
  const auto& hours = std::get<Lasts::Hours>(r.lasts.value);
  const std::int64_t lo = hours._0;
  const std::int64_t hi = hours._1;
  const auto span = static_cast<double>(hi - lo + 1);
  const std::int64_t step = std::min(
      saturating_cast<std::int64_t>(std::floor(std::clamp(roll, 0.0, 1.0) * span)), hi - lo);
  return std::chrono::hours(lo + step);
}

std::int64_t max_hours(const Lasts& lasts) {
  if (const auto* minutes = std::get_if<Lasts::Minutes>(&lasts.value)) {
    return (minutes->_0 + 59) / 60;
  }
  return std::get<Lasts::Hours>(lasts.value)._1;
}

Duration lookback() {
  std::optional<std::int64_t> longest;
  const auto consider = [&longest](std::int64_t hours) {
    longest = longest ? std::max(*longest, hours) : hours;
  };
  for (const EventKind k : EventKind_ALL) {
    const Rule r = rule(k);
    consider(std::max(r.cooldown_hours, max_hours(r.lasts)));
  }
  for (const EventCategory c : EventCategory_ALL) {
    consider(category_rule(c).cooldown_hours);
  }
  return std::chrono::hours(longest.value_or(0));
}

std::vector<EventKind> background_kinds() {
  std::vector<EventKind> kinds;
  for (const EventKind k : EventKind_ALL) {
    if (is_background(k)) {
      kinds.push_back(k);
    }
  }
  for (const EventKind k : EventKind_SPECIAL) {
    if (is_background(k)) {
      kinds.push_back(k);
    }
  }
  return kinds;
}

std::vector<EventKind> offline_kinds(const PersonaTraits& persona) {
  std::vector<EventKind> kinds;
  for (const EventKind k : EventKind_ALL) {
    if (is_offline(k, persona)) {
      kinds.push_back(k);
    }
  }
  for (const EventKind k : EventKind_SPECIAL) {
    if (is_offline(k, persona)) {
      kinds.push_back(k);
    }
  }
  return kinds;
}

bool is_told(EventKind kind, std::uint8_t rung, const PersonaTraits& persona) {
  if (std::ranges::contains(EventKind_SPECIAL, kind)) {
    return false;
  }
  if (kind == EventKind::Busy || kind == EventKind::InBattle) {
    return rung >= CONFIDE_MIN_RUNG;
  }
  if (kind == EventKind::OutShopping && persona.female) {
    return rung >= CONFIDE_MIN_RUNG;
  }
  return !is_offline(kind, persona);
}

} // namespace eros::core
