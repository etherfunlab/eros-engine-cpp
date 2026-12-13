// SPDX-License-Identifier: MIT
#include "eros/core/events.hpp"

#include "events_internal.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string_view>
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

[[maybe_unused]] CategoryRule category_rule(EventCategory category) {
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
[[maybe_unused]] constexpr std::uint8_t CONFIDE_MIN_RUNG = 2;
// The lowest intimacy rung at which she tells of sudden desire.
[[maybe_unused]] constexpr std::uint8_t DESIRE_MIN_RUNG = 3;
// How long after it ended a prior stays live.
[[maybe_unused]] constexpr std::int64_t FOLLOW_WINDOW_HOURS = 48;
// Hours after any offline kind started before any offline kind can start
// again (spec 2026-10-16-life-events-offline-and-scares-design.md §3.4): it
// bounds how often she goes silent.
[[maybe_unused]] constexpr std::int64_t OFFLINE_COOLDOWN_HOURS = 12;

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

} // namespace eros::core
