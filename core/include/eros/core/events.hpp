// SPDX-License-Identifier: MIT
#pragma once

// Life events: what may happen in the persona's day, and which one does (spec
// 2026-10-15-life-events-v2-design.md §3–§5).

#include "eros/core/events_fwd.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace eros::core {

// Every category, in draw order.
inline constexpr std::array<EventCategory, 4> EventCategory_ALL{
    EventCategory::Short,
    EventCategory::Mid,
    EventCategory::Body,
    EventCategory::Trip,
};

// A background lasts days, and incidents happen inside it.
bool is_background(EventCategory self);

// Where a row under way sits: at most one event is live in each slot.
enum class Slot : std::uint8_t { Foreground, Background, Cycle };

// Every kind (`ALL`, then `SPECIAL`) that occupies `slot`.
std::vector<EventKind> kinds_in(Slot slot);

// Every drawable kind, in draw order.
inline constexpr std::array<EventKind, 92> EventKind_ALL{
    EventKind::PoliceEncounter,
    EventKind::AnimalEncounter,
    EventKind::HitStranger,
    EventKind::HitSuperior,
    EventKind::HitClient,
    EventKind::SuddenDesire,
    EventKind::Showering,
    EventKind::Bathing,
    EventKind::OnTheWay,
    EventKind::PeriodScare,
    EventKind::PregnancyScare,
    EventKind::GotBumped,
    EventKind::WantQuarrel,
    EventKind::WantQuarrelStranger,
    EventKind::WantQuarrelSuperior,
    EventKind::WantQuarrelClient,
    EventKind::ScoldedByStranger,
    EventKind::ScoldedBySuperior,
    EventKind::ScoldedByClient,
    EventKind::SawBag,
    EventKind::SawClothes,
    EventKind::AdmiringScenery,
    EventKind::AdmiringArt,
    EventKind::TakingSelfie,
    EventKind::TempWork,
    EventKind::ExMessage,
    EventKind::GotHitByStranger,
    EventKind::GotHitBySuperior,
    EventKind::GotHitByClient,
    EventKind::Breakup,
    EventKind::WorkingOut,
    EventKind::Reading,
    EventKind::Gaming,
    EventKind::AwayFromPhone,
    EventKind::Unwell,
    EventKind::Irritable,
    EventKind::Busy,
    EventKind::InBattle,
    EventKind::Asleep,
    EventKind::OutShopping,
    EventKind::BrosGathering,
    EventKind::SisGathering,
    EventKind::OnTheRoad,
    EventKind::WatchingShow,
    EventKind::HavingSex,
    EventKind::WantToGoOut,
    EventKind::WantToGoHome,
    EventKind::Sick,
    EventKind::Period,
    EventKind::Hospitalized,
    EventKind::PostSurgery,
    EventKind::BusinessTrip,
    EventKind::ShortTrip,
    EventKind::LongTrip,
    EventKind::HometownVisit,
    EventKind::Strip,
    EventKind::BirdEncounter,
    EventKind::ExWantsBack,
    EventKind::WantToQuitJob,
    EventKind::PonderingLife,
    EventKind::Streaking,
    EventKind::WantToSeeSea,
    EventKind::WantHotSpring,
    EventKind::WantSauna,
    EventKind::GotLost,
    EventKind::Drinking,
    EventKind::Smoking,
    EventKind::SmokingWeed,
    EventKind::JustHaveSex,
    EventKind::Masturbating,
    EventKind::MissedRide,
    EventKind::OnABoat,
    EventKind::OnACruise,
    EventKind::OnABus,
    EventKind::OnATrain,
    EventKind::OnAPlane,
    EventKind::Driving,
    EventKind::OnATaxi,
    EventKind::OnACarriage,
    EventKind::UsingToilet,
    EventKind::Raining,
    EventKind::Snowing,
    EventKind::DoingMakeup,
    EventKind::ChangingClothes,
    EventKind::Thundering,
    EventKind::FlashOfInspiration,
    EventKind::Creating,
    EventKind::WatchingTv,
    EventKind::ListeningToRadio,
    EventKind::ReadingNewspaper,
    EventKind::WantToPlayWater,
    EventKind::WantToSwim,
};

// Kinds the writers place directly, never drawn: parsed and stored, not in `ALL`.
inline constexpr std::array<EventKind, 69> EventKind_SPECIAL{
    EventKind::TakingSpace,
    EventKind::FellOut,
    EventKind::TakenAway,
    EventKind::TravelingTogether,
    EventKind::BathingTogether,
    EventKind::OnADate,
    EventKind::ShoweringTogether,
    EventKind::SaunaTogether,
    EventKind::UsingToiletTogether,
    EventKind::SmokingTogether,
    EventKind::AsleepTogether,
    EventKind::HavingSexTogether,
    EventKind::WalkingTogether,
    EventKind::SmokingWeedTogether,
    EventKind::JoggingTogether,
    EventKind::YogaTogether,
    EventKind::StargazingTogether,
    EventKind::HorseRidingTogether,
    EventKind::StreakingTogether,
    EventKind::DrinkingTogether,
    EventKind::HotSpringTogether,
    EventKind::FightingTogether,
    EventKind::WorkingOutTogether,
    EventKind::SwimmingTogether,
    EventKind::ScubaDivingTogether,
    EventKind::SurfingTogether,
    EventKind::WindsurfingTogether,
    EventKind::CyclingTogether,
    EventKind::HikingTogether,
    EventKind::SkiingTogether,
    EventKind::DancingTogether,
    EventKind::AdventuringTogether,
    EventKind::PlayingWithFireTogether,
    EventKind::SingingTogether,
    EventKind::SkinnyDippingTogether,
    EventKind::FreeDivingTogether,
    EventKind::NakedSurfingTogether,
    EventKind::CommittingCrimeTogether,
    EventKind::FishingTogether,
    EventKind::NakedHorseRidingTogether,
    EventKind::NakedYogaTogether,
    EventKind::NakedHikingTogether,
    EventKind::NakedSkiingTogether,
    EventKind::NakedHotSpringTogether,
    EventKind::NakedDancingTogether,
    EventKind::MassagingTogether,
    EventKind::NakedMassagingTogether,
    EventKind::DiscoTogether,
    EventKind::RockClimbingTogether,
    EventKind::EatingMushroomsTogether,
    EventKind::SunbathingTogether,
    EventKind::HouseViewingTogether,
    EventKind::EatingHotpotTogether,
    EventKind::OnHighSpeedRailTogether,
    EventKind::EatingTogether,
    EventKind::DrinkingMilkTeaTogether,
    EventKind::CookingTogether,
    EventKind::FormalDinnerTogether,
    EventKind::SparringTogether,
    EventKind::QuarrelingTogether,
    EventKind::CarBuyingTogether,
    EventKind::CampingTogether,
    EventKind::BarbecuingTogether,
    EventKind::HuntingTogether,
    EventKind::FarmingTogether,
    EventKind::CatchingFishTogether,
    EventKind::NakedCatchingFishTogether,
    EventKind::EatingSeafoodTogether,
    EventKind::CustomTogether,
};

// The kinds a chemistry drop ends while they are under way: the naturism
// kinds and the passion kind, whoever asked, so a row her accepted `bathe_together` or
// `sleep_together` ask placed ends too (spec 2026-11-26-more-together-
// actions-bath-outfit-chemistry-drop-and-custom-together-design.md §6;
// spec 2026-11-27-together-action-groups-design.md §5.1). A test pins it
// to `together_group`.
inline constexpr std::array<EventKind, 15> EventKind_ENDS_ON_CHEMISTRY_DROP{
    EventKind::ShoweringTogether,         EventKind::BathingTogether,
    EventKind::HavingSexTogether,         EventKind::StreakingTogether,
    EventKind::SkinnyDippingTogether,     EventKind::FreeDivingTogether,
    EventKind::NakedSurfingTogether,      EventKind::NakedHorseRidingTogether,
    EventKind::NakedYogaTogether,         EventKind::NakedHikingTogether,
    EventKind::NakedSkiingTogether,       EventKind::NakedHotSpringTogether,
    EventKind::NakedDancingTogether,      EventKind::NakedMassagingTogether,
    EventKind::NakedCatchingFishTogether,
};

// The kinds under which she holds back her `bathe_together` and
// `sleep_together` asks (spec 2026-11-26 §7): the wet kinds and
// `having_sex_together` (spec 2026-11-27-together-action-groups-
// design.md §5.2). A test pins it to `is_wet`.
inline constexpr std::array<EventKind, 13> EventKind_HOLDS_BACK_INTIMATE_ASKS{
    EventKind::BathingTogether,        EventKind::ShoweringTogether,
    EventKind::HotSpringTogether,      EventKind::SaunaTogether,
    EventKind::HavingSexTogether,      EventKind::SwimmingTogether,
    EventKind::ScubaDivingTogether,    EventKind::SurfingTogether,
    EventKind::WindsurfingTogether,    EventKind::SkinnyDippingTogether,
    EventKind::FreeDivingTogether,     EventKind::NakedSurfingTogether,
    EventKind::NakedHotSpringTogether,
};

// The kinds that are sex: any row of one, ever, ends her virginity
// (spec 2026-11-11-stocks-lost-habit-events-and-just-have-sex-design.md
// §4, 2026-11-23-twelve-together-actions-and-propose-design.md §6).
inline constexpr std::array<EventKind, 3> EventKind_SEX{
    EventKind::HavingSex,
    EventKind::JustHaveSex,
    EventKind::HavingSexTogether,
};

// The kinds she wakes from beside the user: once one has ended, her
// first reply may be `drowsy` (spec
// 2026-11-28-dessert-soup-taste-habits-mean-and-drowsy-tones-design.md
// §7.1).
inline constexpr std::array<EventKind, 2> EventKind_WAKES_FROM{
    EventKind::AsleepTogether,
    EventKind::HavingSexTogether,
};

// The stored and wire value.
std::string_view as_str(EventKind self);

std::optional<EventKind> EventKind_parse(std::string_view s);

EventCategory category(EventKind self);

bool is_background(EventKind self);

// The slot a row of this kind occupies while it is under way: the cycle
// for `period` and `period_scare`, the background for every other `body`
// or `trip` kind, the foreground for the rest.
Slot slot(EventKind self);

// Whether the message this kind sends when it starts is written in the
// `emotional` tone, when the deployment has the tone on (spec
// 2026-11-12-emotional-event-messages-design.md §2).
bool speaks_emotionally(EventKind self);

// A kind whose message can carry her picture.
bool is_photo(EventKind self);

// The group of a kind a together action places (spec 2026-11-27-
// together-action-groups-design.md §4.1; spec 2026-12-05-fkk-and-thrill-
// moves-design.md §4). The thrill group holds the adventure, crime, play
// with fire, fight, toilet, weed, scuba, surf and ski kinds, and the
// disco, rock-climbing and mushroom kinds (spec 2026-12-06-together-
// actions-dances-items-habits-and-lucky-color-design.md §2); the naturism
// counterparts of scuba, surf and ski (free diving, naked surf, naked
// ski) stay in the naturism group. `None` for every kind no together action
// places.
std::optional<ActionGroup> together_group(EventKind self);

// Whether the kind happens in water (spec 2026-11-27 §4.2): it drives
// her period roll and her held asks.
bool is_wet(EventKind self);

// The general kind a nude kind is the naked version of (spec 2026-11-27
// §4.3). `None` for every other kind.
std::optional<EventKind> clothed_counterpart(EventKind self);

// Whether a naturism-group kind is the naked version of this one: the
// kinds `clothed_counterpart` returns.
bool has_naturism_counterpart(EventKind self);

// How far a user's `fkk` undresses this together kind (spec
// 2026-12-05-fkk-and-thrill-moves-design.md §6). `None` without `fkk`,
// for a kind no together action places and for the naturism and passion
// groups, which are bare or intimate already. A kind with a naturism
// counterpart goes half-and-half when the pair is romance-compatible and
// stays clothed otherwise; every other kind has both of them bare.
std::optional<Undress> undressed_by_fkk(EventKind self, bool fkk, bool romance_compatible);

// Whether she does it with the user: the date, the trip together and
// every kind a together action places (spec
// 2026-11-24-focused-tone-four-together-actions-and-user-gender-design.md
// §7.2).
bool is_shared(EventKind self);

// Whether the kind takes any persona offline; `is_offline` narrows it to
// one persona. For a reader with no persona in hand, such as a query over
// stored events.
bool may_be_offline(EventKind self);

// A scare that turns out to be nothing once it ends (spec
// 2026-10-16-life-events-offline-and-scares-design.md §5).
bool is_false_alarm(EventKind self);

} // namespace eros::core
