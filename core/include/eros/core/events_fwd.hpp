// SPDX-License-Identifier: MIT
#pragma once

// What `events` and the modules that share its kinds (`cycle`, `types`) need of each other: the
// four enums, and the serde of the two that travel; `Health` and `PastEvent`, which `cycle` reads.

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace eros::core {

// Where a kind sits (§3.1). `Short` and `Mid` are foreground incidents;
// `Body` and `Trip` are background states that last days; the slot a row
// under way takes is `EventKind::slot`'s, which gives `period` and
// `period_scare` one of their own.
enum class EventCategory : std::uint8_t { Short, Mid, Body, Trip };

// The group of an action (spec 2026-11-27-together-action-groups-design.md §4.1;
// spec 2026-12-01-ask-wear-design.md §5): a together action's, by the kind it
// places, and an `ask_wear`'s, by its style. What the engine does with the
// action follows from it.
enum class ActionGroup : std::uint8_t {
  General,
  Nude,
  Thrill,
  // Passion in the docs (spec 2026-11-27-passion-group-design.md §4).
  Sex,
};

// How far the `fkk` flag undresses a together kind (spec 2026-12-05-fkk-and-
// thrill-moves-design.md §6): `Half` is what a kind that has a naturism
// counterpart gets, the clothes staying on, half undone (the counterpart is
// the naked version); `Naked` is what a together kind without one gets, both
// of them bare.
enum class Undress : std::uint8_t { Half, Naked };

// What happens to the persona.
enum class EventKind : std::uint8_t {
  PoliceEncounter,
  AnimalEncounter,
  HitStranger,
  HitSuperior,
  HitClient,
  SuddenDesire,
  Showering,
  Bathing,
  OnTheWay,
  PeriodScare,
  PregnancyScare,
  GotBumped,
  WantQuarrel,
  WantQuarrelStranger,
  WantQuarrelSuperior,
  WantQuarrelClient,
  ScoldedByStranger,
  ScoldedBySuperior,
  ScoldedByClient,
  SawBag,
  SawClothes,
  AdmiringScenery,
  AdmiringArt,
  TakingSelfie,
  TempWork,
  ExMessage,
  GotHitByStranger,
  GotHitBySuperior,
  GotHitByClient,
  Breakup,
  WorkingOut,
  Reading,
  Gaming,
  AwayFromPhone,
  Unwell,
  Irritable,
  Busy,
  InBattle,
  Asleep,
  OutShopping,
  BrosGathering,
  SisGathering,
  OnTheRoad,
  WatchingShow,
  HavingSex,
  WantToGoOut,
  WantToGoHome,
  Sick,
  Period,
  Hospitalized,
  PostSurgery,
  BusinessTrip,
  ShortTrip,
  LongTrip,
  HometownVisit,
  TakingSpace,
  FellOut,
  // She was arrested and the user did not bail her out: written when the
  // user declines her `bail_out` ask (spec 2026-12-13-five-accessories-
  // shoes-six-card-keys-two-worlds-windsurf-five-life-events-served-model-
  // and-card-v1-7-3-design.md §10.3). Twelve hours out of reach.
  TakenAway,
  // She and the user are away together: written when the user accepts her
  // `travel_together` ask.
  TravelingTogether,
  // She undresses for the user and sends a picture (spec
  // 2026-11-08-strip-and-world-setting-design.md §3).
  Strip,
  BirdEncounter,
  ExWantsBack,
  WantToQuitJob,
  PonderingLife,
  Streaking,
  WantToSeeSea,
  WantHotSpring,
  WantSauna,
  GotLost,
  Drinking,
  Smoking,
  SmokingWeed,
  JustHaveSex,
  Masturbating,
  // She missed her ride: only on a trip.
  MissedRide,
  // She is on a boat: only on a trip (spec 2026-11-19-vehicles-actions-
  // species-design.md §2).
  OnABoat,
  // She is on a cruise ship: only on a leisure trip.
  OnACruise,
  // She is on a coach: only on a trip.
  OnABus,
  // She is on a train: only on a trip.
  OnATrain,
  // She is on a plane: only on a trip.
  OnAPlane,
  // She is driving: only on a trip.
  Driving,
  // She is in a taxi: only on a trip, in a modern world (spec
  // 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §5).
  OnATaxi,
  // She is in a carriage: only on a trip, in a fantasy world (spec
  // 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §5).
  OnACarriage,
  // She and the user take a bath together: written when the user accepts
  // her `bathe_together` ask, or she accepts the user's `bath_together`.
  BathingTogether,
  // She is out on a date with the user: written when the user's `date`
  // invitation is accepted, and ended when the activity does.
  OnADate,
  // She is in the bathroom for a few minutes: any world, not a machine.
  UsingToilet,
  // It is raining where she is (spec 2026-12-08-card-v1-5-persona-keys-
  // weather-rides-and-coat-design.md §4).
  Raining,
  // It is snowing where she is: drawn only in December, January and
  // February on her clock (spec 2026-12-08-card-v1-5-persona-keys-weather-
  // rides-and-coat-design.md §4).
  Snowing,
  // It is thundering where she is: drawn only while rain is her newest
  // event and ended within the hour (spec 2026-12-09-world-classes-six-
  // together-actions-leaf-makeup-thunder-design.md §7).
  Thundering,
  // She is doing her makeup, or changing clothes: a female persona's, half
  // an hour, and every picture while either is under way shows her half
  // undone (spec 2026-12-09-world-classes-six-together-actions-leaf-
  // makeup-thunder-design.md §6). She changes only in a world with clothes.
  DoingMakeup,
  ChangingClothes,
  // An idea has just struck her, or she is creating something (spec
  // 2026-12-10-one-pass-over-the-worlds-the-nature-class-world-rules-four-
  // give-items-and-two-life-events-design.md §7): the idea makes the
  // creating likelier, and both weigh more in a world of artists.
  FlashOfInspiration,
  Creating,
  // She is watching television, listening to the radio or reading a
  // newspaper: each in the worlds that have it (spec 2026-12-13-five-
  // accessories-shoes-six-card-keys-two-worlds-windsurf-five-life-events-
  // served-model-and-card-v1-7-3-design.md §9).
  WatchingTv,
  ListeningToRadio,
  ReadingNewspaper,
  // She wants to go and play in the water, or to swim (§9.1): wishes, as
  // `want_to_see_sea` is.
  WantToPlayWater,
  WantToSwim,
  // She and the user shower together: written when she accepts the user's
  // `shower_together`.
  ShoweringTogether,
  // She and the user take a sauna together: written when she accepts the
  // user's `sauna_together`.
  SaunaTogether,
  // She and the user use the toilet together: written when she accepts the user's
  // `toilet_together`.
  UsingToiletTogether,
  // She and the user smoke together: written when she accepts the user's
  // `smoke_together`.
  SmokingTogether,
  // She and the user sleep side by side; she still answers: written when she accepts the user's
  // `fall_asleep_together`.
  AsleepTogether,
  // She and the user are in bed together: written when she accepts the user's
  // `sex_together`.
  HavingSexTogether,
  // She and the user take a walk together: written when she accepts the user's
  // `walk_together`.
  WalkingTogether,
  // She and the user smoke weed together: written when she accepts the user's
  // `smoke_weed_together`.
  SmokingWeedTogether,
  // She and the user jog together: written when she accepts the user's
  // `jog_together`.
  JoggingTogether,
  // She and the user do yoga together: written when she accepts the user's
  // `yoga_together`.
  YogaTogether,
  // She and the user watch the stars together: written when she accepts the user's
  // `stargaze_together`.
  StargazingTogether,
  // She and the user ride horses together: written when she accepts the user's
  // `ride_horse_together`.
  HorseRidingTogether,
  // She and the user streak together: written when she accepts the user's
  // `streak_together`.
  StreakingTogether,
  // She and the user drink together: written when she accepts the user's
  // `drink_together`.
  DrinkingTogether,
  // She and the user soak in a hot spring: written when she accepts the
  // user's `hot_spring_together`.
  HotSpringTogether,
  // She and the user fight side by side: written when she accepts the
  // user's `fight_together`; only in a `fantasy` world.
  FightingTogether,
  // She and the user work out together: written when she accepts the
  // user's `workout_together` (spec 2026-11-24-focused-tone-four-together-
  // actions-and-user-gender-design.md §6).
  WorkingOutTogether,
  // She and the user swim together: written when she accepts the user's
  // `swim_together`.
  SwimmingTogether,
  // She and the user scuba-dive together: written when she accepts the
  // user's `scuba_dive_together`.
  ScubaDivingTogether,
  // She and the user surf together: written when she accepts the user's
  // `surf_together`.
  SurfingTogether,
  // She and the user windsurf together: written when she accepts the
  // user's `windsurf_together` (spec 2026-12-13-five-accessories-shoes-six-
  // card-keys-two-worlds-windsurf-five-life-events-served-model-and-card-
  // v1-7-3-design.md §8). It has no naked counterpart.
  WindsurfingTogether,
  // She and the user cycle together: written when she accepts the user's
  // `cycle_together`; only in a `modern` world.
  CyclingTogether,
  // She and the user hike together: written when she accepts the user's
  // `hike_together`.
  HikingTogether,
  // She and the user ski together: written when she accepts the user's
  // `ski_together`.
  SkiingTogether,
  // She and the user dance together: written when she accepts the user's
  // `dance_together` (spec 2026-11-26-more-together-actions-bath-outfit-
  // chemistry-drop-and-custom-together-design.md §4).
  DancingTogether,
  // She and the user go adventuring together: written when she accepts
  // the user's `adventure_together`.
  AdventuringTogether,
  // She and the user play with fire together: written when she accepts
  // the user's `play_with_fire_together`.
  PlayingWithFireTogether,
  // She and the user sing together: written when she accepts the user's
  // `sing_together`.
  SingingTogether,
  // She and the user skinny-dip together: written when she accepts the
  // user's `skinny_dip_together`.
  SkinnyDippingTogether,
  // She and the user free-dive naked together: written when she accepts
  // the user's `free_dive_together`.
  FreeDivingTogether,
  // She and the user surf naked together: written when she accepts the
  // user's `surf_naked_together`.
  NakedSurfingTogether,
  // She and the user commit a crime together: written when she accepts
  // the user's `commit_crime_together`; it names no crime.
  CommittingCrimeTogether,
  // She and the user go fishing together: written when she accepts the
  // user's `fish_together` (spec 2026-11-27-swim-outfit-ladder-and-fish-
  // together-design.md §6.1).
  FishingTogether,
  // She and the user ride a horse naked together: written when she accepts
  // the user's `ride_horse_naked_together` (spec 2026-11-27 §6.2).
  NakedHorseRidingTogether,
  // She and the user do yoga, hike or take a hot spring naked together:
  // written when she accepts the user's `yoga_naked_together`,
  // `hike_naked_together` or `hot_spring_naked_together` (spec
  // 2026-11-27-together-action-groups-design.md §6).
  NakedYogaTogether,
  NakedHikingTogether,
  // She and the user ski naked together: written when she accepts the
  // user's `ski_naked_together`.
  NakedSkiingTogether,
  NakedHotSpringTogether,
  // She and the user dance naked together: written when she accepts the
  // user's `dance_naked_together` (spec 2026-11-28-dance-massage-and-
  // passion-actions-design.md §4.2).
  NakedDancingTogether,
  // The user gives her a massage: written when she accepts the user's
  // `massage_together` (spec 2026-11-28 §5).
  MassagingTogether,
  // She and the user undress and massage each other: written when she
  // accepts the user's `massage_naked_together` (spec 2026-11-28 §5).
  NakedMassagingTogether,
  // She and the user go to a disco, climb rock, eat magic mushrooms,
  // sunbathe, view a house, eat hot pot or ride a high-speed train:
  // written when she accepts the user's `disco_together`,
  // `rock_climb_together`, `mushroom_together`, `sunbathe_together`,
  // `view_house_together`, `hotpot_together` or
  // `high_speed_rail_together` (spec 2026-12-06-together-actions-dances-
  // items-habits-and-lucky-color-design.md §2). The disco, the house and
  // the train only in a `modern` world.
  DiscoTogether,
  RockClimbingTogether,
  EatingMushroomsTogether,
  SunbathingTogether,
  HouseViewingTogether,
  EatingHotpotTogether,
  OnHighSpeedRailTogether,
  // She and the user eat a meal, drink a milk tea or cook: written when
  // she accepts the user's `treat_meal` or `ask_treat_meal`,
  // `treat_milk_tea` or `ask_treat_milk_tea`, or `cook_together`; a meal
  // also when the user accepts her `eat_together` (spec 2026-12-08-card-
  // v1-6-cooking-treats-and-meal-invitations-design.md §3, §4).
  EatingTogether,
  DrinkingMilkTeaTogether,
  CookingTogether,
  // She and the user dine formally: written only when the user accepts
  // her `formal_dinner` (spec 2026-12-08-card-v1-6-cooking-treats-and-
  // meal-invitations-design.md §4.1).
  FormalDinnerTogether,
  // She and the user spar, quarrel, buy a car, camp, barbecue or hunt:
  // written when she accepts the user's `spar_together`,
  // `quarrel_together`, `buy_car_together`, `camp_together`,
  // `bbq_together` or `hunt_together` (spec 2026-12-09-world-classes-six-
  // together-actions-leaf-makeup-thunder-design.md §4). A car is bought
  // only in a world that has it (§4.3).
  SparringTogether,
  QuarrelingTogether,
  CarBuyingTogether,
  CampingTogether,
  BarbecuingTogether,
  HuntingTogether,
  // She and the user farm, catch fish, catch fish naked or eat seafood:
  // written when she accepts the user's `farm_together`,
  // `catch_fish_together`, `catch_fish_naked_together` or
  // `seafood_together` (spec
  // 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md
  // §4). None is world-bound and none is in water.
  FarmingTogether,
  CatchingFishTogether,
  NakedCatchingFishTogether,
  EatingSeafoodTogether,
  // She and the user do the thing the user named: written when she
  // accepts the user's `custom_together` (spec 2026-11-26 §8). The row's
  // `message_id` is the user's message, which holds the text.
  CustomTogether,
};

// How the persona's body fares (§4): it scales the `body` category.
enum class Health : std::uint8_t { Weak, Normal, Strong };

// `Default`: `Normal`, not the first enumerator.
[[nodiscard]] constexpr Health Health_default() { return Health::Normal; }

// `art_metadata.health`; nullopt for any other value.
std::optional<Health> Health_parse(std::string_view s);

// An event that already happened (or is under way).
struct PastEvent {
  EventKind kind;
  Timestamp started_at;
  Timestamp ends_at;

  bool operator==(const PastEvent&) const = default;
};

void to_json(Json& j, EventCategory value);
void from_json(const Json& j, EventCategory& value);

void to_json(Json& j, EventKind value);
void from_json(const Json& j, EventKind& value);

} // namespace eros::core
