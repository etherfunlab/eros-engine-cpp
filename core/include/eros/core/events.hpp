// SPDX-License-Identifier: MIT
#pragma once

// Life events: what may happen in the persona's day, and which one does (spec
// 2026-10-15-life-events-v2-design.md §3–§5).

#include "eros/core/cycle.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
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

// The world a persona lives in, `art_metadata.setting` (spec
// 2026-11-08-strip-and-world-setting-design.md §4; spec 2026-12-09-card-v1-6-1-design.md
// §7; spec 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-
// card-v1-6-2-worlds-design.md §6.1; spec 2026-12-10-one-pass-over-the-
// worlds-the-nature-class-world-rules-four-give-items-and-two-life-events-
// design.md §3). Absent or unknown reads as `Modern`.
enum class Setting : std::uint8_t {
  Modern,
  Fantasy,
  // A neon city run by corporations.
  Cyberpunk,
  // After the end of the world.
  Wasteland,
  // Brass, steam and gaslight.
  Steampunk,
  // An electronic future where everyone is digital life, a mind living in
  // data.
  Digital,
  // A world of creatures their trainers catch, raise and battle.
  MonsterTrainer,
  // Antiquity.
  Ancient,
  // The Middle Ages.
  Medieval,
  // The Renaissance.
  Renaissance,
  // The age of sail and discovery.
  AgeOfDiscovery,
  // Steam, factories and railways.
  IndustrialRevolution,
  // The adventure world of an online role-playing game.
  Mmorpg,
  // Nomad households on the grassland, following water and grass: a world
  // of the nature class (spec 2026-12-10-one-pass-over-the-worlds-the-
  // nature-class-world-rules-four-give-items-and-two-life-events-design.md
  // §4).
  Steppe,
  AncientRome,
  AncientGreece,
  AncientEgypt,
  // The Old Stone Age.
  Paleolithic,
  // The Shang court of the lake of wine and the forest of meat.
  Shang,
  // A space age where aliens have come and samurai are still about.
  Space,
  // The communist world of great harmony.
  CommunistUtopia,
  // A dream, where anything can happen: every kind fits.
  Dream,
  // Secret agents from the Second World War through the Cold War (spec
  // 2026-12-12-worlds-into-premises-eight-premises-card-v1-7-2-and-event-
  // cue-absence-design.md §4.2).
  WartimeSpy,
  // An era in which clothes do not exist (spec 2026-12-09-unclothed-world-
  // battle-maidens-and-four-wear-styles-design.md §2).
  Unclothed,
  // The battle maidens' land, whose fighters do not mind being seen (§3).
  BattleMaidens,
  // Wizards and a school of magic, hidden from ordinary eyes (spec
  // 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-
  // v1-6-2-worlds-design.md §6, as are the worlds below).
  WizardSchool,
  // A society that honours science and mathematics, run by engineers and
  // scientists.
  Technocracy,
  // Turbulent years between an old order and a new one.
  Upheaval,
  // A new era just after a war, everything to rebuild.
  Rebuilding,
  // An alien fleet is on its way, and mankind lives on a countdown.
  AlienArrival,
  // The age when the world had just been made.
  DawnOfCreation,
  // All land has sunk, and people drift on the sea.
  DrownedWorld,
  // A premise: some people have strange powers and duel in secret (spec
  // 2026-12-12-worlds-into-premises-eight-premises-card-v1-7-2-and-event-
  // cue-absence-design.md §5).
  UncannyPowers,
  // A world where everyone is an artist.
  Artists,
  // A world where everyone is a philosopher.
  Philosophers,
  // A world where everyone is an economist.
  Economists,
  // A dark age of fallen civilisation.
  DarkAge,
  // The sun no longer rises.
  EternalNight,
  // The sun never sets.
  EternalDay,
  // A world of ice, where people survive in the snow.
  Frozen,
  // Tribal life deep in the rainforest.
  Rainforest,
  // The world of great harmony, where all under heaven is held in common
  // (spec 2026-12-10-one-pass-over-the-worlds-the-nature-class-world-rules-
  // four-give-items-and-two-life-events-design.md §3.3).
  Harmony,
  // A virus and the walking dead; everyone keeps very clean (§6.2).
  Outbreak,
  // Mankind is near extinction.
  SurvivalCrisis,
  // A city-state that worships the body and likes to show it (§6.2).
  BodyCult,
  // After the end, all of mankind lives on one train that never stops.
  LastTrain,
  // The boom years of neon and city pop; everyone loves money (§6.2).
  BoomYears,
  // The golden age of the caliphs, as the Thousand and One Nights tell it.
  ArabianNights,
  // The years of the Great Depression (spec 2026-12-10-one-pass-over-the-
  // worlds-the-nature-class-world-rules-four-give-items-and-two-life-
  // events-design.md §3, as are the worlds below), every trade withered.
  GreatDepression,
  // A premise: a city with a high crime rate, where everyone takes risks
  // and steals (v3.0.2 §5.4).
  CrimeCity,
  // A small market town where humans and beastfolk live together, slovenly
  // and easy-going.
  BeastfolkTown,
  // The hidden village of the ninja.
  NinjaVillage,
  // A fairy-tale world of princesses, castles and talking animals.
  FairyTale,
  // The age of the Viking raiders.
  Vikings,
  // The Vedic age.
  Vedic,
  // Mesopotamia, the land between the two rivers.
  Mesopotamia,
  // The age when dinosaurs roam.
  DinosaurAge,
  // Atlantis, given over to pleasure, a world without weapons (§5.1).
  Atlantis,
  // A feudal society of slavery, masters and slaves sharply apart.
  SlaveFeudal,
  // The caravans and oasis city-states of the Silk Road.
  SilkRoad,
  // The city-states of the old civilisations of the Maya and the Aztecs.
  Mesoamerica,
  // The land of the dead, where the departed join their families on feast
  // days.
  LandOfTheDead,
  Atompunk,
  // The age when mankind sails and settles space: deep-space ships, star
  // fleets and a base on the Moon.
  DeepSpace,
  // Mankind pilots giant humanoid weapons against the enemy that comes,
  // from the fortress cities of Earth out to the space colonies.
  MechaWar,
  // Country households out in nature, living by farming, herding, fishing,
  // hunting and the woods (§4).
  Nature,
  // Fishing villages by the sea and on its islands, living by the catch
  // (§4).
  Seaside,
  // A small island cut off from the world (§4).
  RemoteIsland,
  // The age of the cowboys of the West (§4).
  WildWest,
  // A police state, with someone watching everywhere.
  PoliceState,
  // A world where penguins rule mankind.
  PenguinRule,
  // A world where time is the currency and lifespans are bought and sold.
  TimeCurrency,
  // A world where everyone loves a drink and has a keen palate (§5.2).
  Drinkers,
  // A world that puts sex above everything (§5.2).
  ErosFirst,
  // A world where nobody wears underwear (§5.3).
  NoUnderwear,
  // A world where nobody wears outer clothes: underwear, swimwear,
  // bathrobes, towels and sexy nightwear only (§5.3).
  NoOuterwear,
  // A world where leaves are the only clothes (§5.3).
  LeafClothes,
  // A world without firearms (§5.1).
  NoFirearms,
  // A world where the rain never stops (§5.4).
  AlwaysRaining,
  // A world without toilets (spec 2026-12-12-worlds-into-premises-eight-
  // premises-card-v1-7-2-and-event-cue-absence-design.md §5.5).
  NoToilets,
  // A premise: the world is under the sea, and people live in the water
  // (spec 2026-12-13-five-accessories-shoes-six-card-keys-two-worlds-
  // windsurf-five-life-events-served-model-and-card-v1-7-3-design.md §7).
  // It has no weather, and no sea to go and see.
  Undersea,
  // The world inside a video game (§7): a place of the `cyber` class.
  VideoGame,
};

// `Default`: `Modern`, which is also the first enumerator.
[[nodiscard]] constexpr Setting Setting_default() { return Setting::Modern; }

inline constexpr std::array<Setting, 82> Setting_ALL{
    Setting::Modern,          Setting::Fantasy,        Setting::Cyberpunk,
    Setting::Wasteland,       Setting::Steampunk,      Setting::Digital,
    Setting::MonsterTrainer,  Setting::Ancient,        Setting::Medieval,
    Setting::Renaissance,     Setting::AgeOfDiscovery, Setting::IndustrialRevolution,
    Setting::Mmorpg,          Setting::Steppe,         Setting::AncientRome,
    Setting::AncientGreece,   Setting::AncientEgypt,   Setting::Paleolithic,
    Setting::Shang,           Setting::Space,          Setting::CommunistUtopia,
    Setting::Dream,           Setting::WartimeSpy,     Setting::Unclothed,
    Setting::BattleMaidens,   Setting::WizardSchool,   Setting::Technocracy,
    Setting::Upheaval,        Setting::Rebuilding,     Setting::AlienArrival,
    Setting::DawnOfCreation,  Setting::DrownedWorld,   Setting::UncannyPowers,
    Setting::Artists,         Setting::Philosophers,   Setting::Economists,
    Setting::DarkAge,         Setting::EternalNight,   Setting::EternalDay,
    Setting::Frozen,          Setting::Rainforest,     Setting::Harmony,
    Setting::Outbreak,        Setting::SurvivalCrisis, Setting::BodyCult,
    Setting::LastTrain,       Setting::BoomYears,      Setting::ArabianNights,
    Setting::GreatDepression, Setting::CrimeCity,      Setting::BeastfolkTown,
    Setting::NinjaVillage,    Setting::FairyTale,      Setting::Vikings,
    Setting::Vedic,           Setting::Mesopotamia,    Setting::DinosaurAge,
    Setting::Atlantis,        Setting::SlaveFeudal,    Setting::SilkRoad,
    Setting::Mesoamerica,     Setting::LandOfTheDead,  Setting::Atompunk,
    Setting::DeepSpace,       Setting::MechaWar,       Setting::Nature,
    Setting::Seaside,         Setting::RemoteIsland,   Setting::WildWest,
    Setting::PoliceState,     Setting::PenguinRule,    Setting::TimeCurrency,
    Setting::Drinkers,        Setting::ErosFirst,      Setting::NoUnderwear,
    Setting::NoOuterwear,     Setting::LeafClothes,    Setting::NoFirearms,
    Setting::AlwaysRaining,   Setting::NoToilets,      Setting::Undersea,
    Setting::VideoGame,
};

// How she takes something a card key names: `art_metadata.dance`,
// `naturism` and `risky` (spec 2026-11-28-dance-styles-design.md §7).
// Absent or unknown reads as `Neutral`. Read by the taste roll alone.
enum class Taste : std::uint8_t { Love, Neutral, Dislike };

// `Default`: `Neutral`, not the first enumerator.
[[nodiscard]] constexpr Taste Taste_default() { return Taste::Neutral; }

std::optional<Taste> Taste_parse(std::string_view s);

// The five classes the worlds fall into (spec 2026-12-09-world-classes-six-
// together-actions-leaf-makeup-thunder-design.md §2.1): `modern` from the
// Industrial Revolution on; `fantasy`, and every age before it, the ancient
// ones as a literary backdrop; `scifi`, science fiction and steampunk, the
// wasteland included; `cyber`; and `nature`, life lived off the land, close
// to modern (spec 2026-12-10-one-pass-over-the-worlds-the-nature-class-world-
// rules-four-give-items-and-two-life-events-design.md §4). It follows from
// `setting` and reaches no wire field, and no prompt but through a world of
// the nature class, the `nature` premise included (`Worlds::lives_off_the_land`;
// §4.3).
enum class WorldClass : std::uint8_t { Modern, Fantasy, Scifi, Cyber, Nature };

// Whether clothes exist in this world: `false` for `unclothed` alone
// (spec 2026-12-09-unclothed-world-battle-maidens-and-four-wear-styles-
// design.md §2).
bool has_clothes(Setting self);

// Whether toilets exist in this world: `false` for `no_toilets` alone
// (spec 2026-12-12-worlds-into-premises-eight-premises-card-v1-7-2-and-
// event-cue-absence-design.md §5.5). Without them `using_toilet` is
// never drawn and a `toilet_together` is refused before the judge.
bool has_toilets(Setting self);

// Whether firearms exist in this world: `false` for `no_firearms`, and
// for `atlantis`, which has no weapons at all (spec 2026-12-10-one-pass-
// over-the-worlds-the-nature-class-world-rules-four-give-items-and-two-
// life-events-design.md §5.1). Without them a `give` of `gun` is refused
// before the judge.
bool has_firearms(Setting self);

// Whether weapons exist in this world: `false` for `atlantis` alone
// (§5.1). Without them `fighting_together` never fits and a `give` of
// `knife` is refused before the judge.
bool has_weapons(Setting self);

// The line this world gives the wardrobe steward for `[世界规则]`, when
// it has one (spec 2026-12-10-one-pass-over-the-worlds-the-nature-class-
// world-rules-four-give-items-and-two-life-events-design.md §5.3): the
// rule of each of the three clothing premises, and the one line every
// world of the nature class shares (§4.3), the `nature` premise among
// them.
std::optional<std::string_view> clothing_line(Setting self);

// Whether an `ask_wear` of `style` remains in this world (§5.3):
// `no_underwear` leaves every style but `underwear` and `lingerie`;
// `no_outerwear` leaves `underwear`, `lingerie`, `sexy_pajamas`,
// `swimsuit`, `bathrobe` and `towel`; `leaf_clothes` leaves `leaves` and
// `leaf`; every other world leaves them all. An ask for a style that
// does not remain is refused before the judge.
bool wears(Setting self, WearStyle style);

// Whether this world is a premise, a statement about how things are
// with no era or land of its own, and not a place (spec 2026-12-10-
// card-v1-7-composite-worlds-world-system-follows-the-card-and-four-
// keys-design.md §2.2; spec 2026-12-10-one-pass-over-the-worlds-the-
// nature-class-world-rules-four-give-items-and-two-life-events-design.md
// §3.2). Among several worlds a premise brings its rules and no list,
// but for `fighting_together` with `uncanny_powers` or `crime_city`,
// and `ancient` or `nature` give the list when no place does (spec
// 2026-12-12-worlds-into-premises-eight-premises-card-v1-7-2-and-event-
// cue-absence-design.md §5.1, §5.3); alone it is read as every world
// is.
bool is_premise(Setting self);

// `art_metadata.hygienic` as this world reads it (§6.2): what the card
// writes, and in `outbreak` an absent key reads `true`.
std::optional<bool> hygienic(Setting self, std::optional<bool> card);

// `art_metadata.loves_money` as this world reads it (§6.2): what the
// card writes; an absent key reads `true` in `boom_years` and `false`
// everywhere else.
bool loves_money(Setting self, std::optional<bool> card);

// `art_metadata.risky` as this world reads it (spec 2026-12-12-worlds-
// into-premises-eight-premises-card-v1-7-2-and-event-cue-absence-
// design.md §5.4): in `crime_city` a neutral or absent key reads
// `love`; what the card writes otherwise is kept.
Taste risky(Setting self, Taste card);

// `art_metadata.loves_stealing` as this world reads it (§5.4): what the
// card writes; an absent key reads `true` in `crime_city` and `false`
// everywhere else.
bool loves_stealing(Setting self, std::optional<bool> card);

// `art_metadata.alcoholic` as this world reads it (spec 2026-12-10-one-
// pass-over-the-worlds-the-nature-class-world-rules-four-give-items-and-
// two-life-events-design.md §5.2): what the card writes, and in
// `drinkers` an absent key reads `true`.
std::optional<bool> alcoholic(Setting self, std::optional<bool> card);

// `art_metadata.sex_addict` as this world reads it (§5.2): what the
// card writes, and in `eros_first` an absent key reads `true`.
std::optional<bool> sex_addict(Setting self, std::optional<bool> card);

// The class this world belongs to (spec 2026-12-09-world-classes-six-
// together-actions-leaf-makeup-thunder-design.md §2.1; spec 2026-12-10-
// break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-
// design.md §6.1; spec 2026-12-10-one-pass-over-the-worlds-the-nature-
// class-world-rules-four-give-items-and-two-life-events-design.md §3). It
// carries the part of the bound kinds its worlds share; the nature class
// alone also reaches two prompts, through its places (§4.3). Rust's
// `class`, which is a keyword here.
WorldClass class_(Setting self);

std::optional<Setting> Setting_parse(std::string_view s);

// The worlds a persona lives in at once, `art_metadata.setting` (spec
// 2026-12-10-card-v1-7-composite-worlds-world-system-follows-the-card-and-
// four-keys-design.md §2): up to five distinct places and eight distinct
// premises (`Worlds::of`), in the card's order. One member is that world and
// nothing more; several combine as the union of what the places among them
// have, and a member's prohibition (no clothes, no toilets, and those of spec
// 2026-12-10-one-pass-over-the-worlds-the-nature-class-world-rules-four-give-
// items-and-two-life-events-design.md §5.1) holds for them all. `Default` is
// `modern` alone.
class Worlds {
public:
  // How many places a card can live in at once (spec 2026-12-12-worlds-
  // into-premises-eight-premises-card-v1-7-2-and-event-cue-absence-
  // design.md §6).
  static constexpr std::size_t PLACES = 5;

  // How many premises a card can lay over them, counted apart (§6).
  static constexpr std::size_t PREMISES = 8;

  // `Default`: `modern` alone.
  Worlds() : Worlds(Setting_default()) {}

  // `From<Setting>`: one world and nothing more; Rust's `impl Into<Worlds>` parameters take a
  // `Setting` through this conversion.
  Worlds(Setting setting) : members_{}, len_{1} { members_.fill(setting); }

  // The first `PLACES` distinct places and the first `PREMISES` distinct
  // premises of `settings`, in their order: a member past its own cap is
  // dropped where it stands and the members after it are still read.
  // `modern` alone when there is none.
  static Worlds of(std::span<const Setting> settings);

  // The worlds a card's `setting` names (§2.1): a string names one, an
  // array up to five places and eight premises (`Worlds::of`), its
  // unknown keys, non-strings and repeats dropped.
  // nullopt when it names no world the engine knows; that card lives in
  // `modern` (`Worlds()`). A null `setting` is an absent key.
  static std::optional<Worlds> from_card(const Value* setting);

  bool operator==(const Worlds&) const = default;

  // Her worlds, in the card's order. The span views this object's own array, so a temporary is
  // refused.
  [[nodiscard]] std::span<const Setting> members() const&;
  [[nodiscard]] std::span<const Setting> members() const&& = delete;

  [[nodiscard]] bool contains(Setting setting) const;

  // Whether clothes exist: `false` with a world without them among her
  // worlds (`has_clothes(Setting)`; §2.2).
  [[nodiscard]] bool has_clothes() const;

  // Whether toilets exist: `false` with a world without them among her
  // worlds (`has_toilets(Setting)`; §2.2).
  [[nodiscard]] bool has_toilets() const;

  // Whether firearms exist: `false` with a world without them among her
  // worlds (`has_firearms(Setting)`; spec 2026-12-10-one-pass-over-the-
  // worlds-the-nature-class-world-rules-four-give-items-and-two-life-
  // events-design.md §5.1).
  [[nodiscard]] bool has_firearms() const;

  // Whether weapons exist (`has_weapons(Setting)`; §5.1).
  [[nodiscard]] bool has_weapons() const;

  // The lines her worlds give the wardrobe steward, in the card's order
  // (`clothing_line(Setting)`; §5.3); empty when none of them has one.
  // The nature class's line is there once, however many of its places are
  // among them (§4.3).
  [[nodiscard]] std::vector<std::string_view> clothing_lines() const;

  // Whether an `ask_wear` of `style` remains: `true` when every one of
  // her worlds leaves it (`wears(Setting, WearStyle)`; §5.3).
  [[nodiscard]] bool wears(WearStyle style) const;

  // Whether a world of the nature class is among her worlds (§4.3): one
  // is enough, in any order. The `nature` premise counts, over any place
  // (spec 2026-12-12-worlds-into-premises-eight-premises-card-v1-7-2-and-
  // event-cue-absence-design.md §5.2).
  [[nodiscard]] bool lives_off_the_land() const;

  // `art_metadata.hygienic` as her worlds read it: what the card writes,
  // else what any of them gives an absent key (`hygienic(Setting, ...)`).
  [[nodiscard]] std::optional<bool> hygienic(std::optional<bool> card) const;

  // `art_metadata.loves_money` as her worlds read it: `true` when any of
  // them reads it so (`loves_money(Setting, ...)`).
  [[nodiscard]] bool loves_money(std::optional<bool> card) const;

  // `art_metadata.risky` as her worlds read it: `love` for a neutral or
  // absent key when any of them reads it so (`risky(Setting, ...)`).
  [[nodiscard]] Taste risky(Taste card) const;

  // `art_metadata.loves_stealing` as her worlds read it: `true` when any
  // of them reads it so (`loves_stealing(Setting, ...)`).
  [[nodiscard]] bool loves_stealing(std::optional<bool> card) const;

  // `art_metadata.alcoholic` as her worlds read it: what the card writes,
  // else what any of them gives an absent key (`alcoholic(Setting, ...)`).
  [[nodiscard]] std::optional<bool> alcoholic(std::optional<bool> card) const;

  // `art_metadata.sex_addict` as her worlds read it: what the card
  // writes, else what any of them gives an absent key
  // (`sex_addict(Setting, ...)`).
  [[nodiscard]] std::optional<bool> sex_addict(std::optional<bool> card) const;

private:
  // Whether her worlds have a kind of `WORLD_BOUND` (§2.2): a single
  // world by its own list; several when any place among them has it, a
  // premise (`is_premise`) bringing no list. With no place
  // among them the list is `ancient`'s, else `nature`'s, else `modern`'s;
  // and `uncanny_powers` or `crime_city` among them gives
  // `fighting_together` whatever the places have (spec 2026-12-12-worlds-
  // into-premises-eight-premises-card-v1-7-2-and-event-cue-absence-
  // design.md §5.1, §5.3).
  [[nodiscard]] bool has_bound(EventKind kind) const;

  friend bool fits(EventKind self, const Worlds& worlds);

  std::array<Setting, PLACES + PREMISES> members_;
  std::size_t len_;
};

// How much of her day is work, `art_metadata.employed` (spec
// 2026-11-11-eight-short-events-and-hygienic-design.md §4). Absent or
// unknown reads as `PartTime`.
enum class Employment : std::uint8_t { Free, PartTime, FullTime };

// `Default`: `PartTime`, not the first enumerator.
[[nodiscard]] constexpr Employment Employment_default() { return Employment::PartTime; }

std::optional<Employment> Employment_parse(std::string_view s);

// Where a foreground kind happens (spec 2026-11-11-outdoorsy-missed-ride-
// and-accept-ends-incident-design.md §4).
enum class Place : std::uint8_t { Outdoor, Neutral, Indoor };

// `art_metadata.outdoorsy`: whether she leans outdoors or stays in (spec
// 2026-11-11-outdoorsy-missed-ride-and-accept-ends-incident-design.md §5).
// Absent or unknown reads as `Neutral`.
enum class Outdoorsy : std::uint8_t { Outdoor, Neutral, Indoor };

// `Default`: `Neutral`, not the first enumerator.
[[nodiscard]] constexpr Outdoorsy Outdoorsy_default() { return Outdoorsy::Neutral; }

std::optional<Outdoorsy> Outdoorsy_parse(std::string_view s);

// The persona's settings the draw reads (§4). A value-initialised one is a
// persona with none of them.
struct PersonaTraits {
  // `art_metadata.gender` is `"female"`: the gate on the shopping finds
  // and `pregnancy_scare`, and what takes `out_shopping` offline.
  bool female = false;
  Health health = Health_default();
  bool prefer_trip = false;
  // Weighs only `mid` kinds; any other kind listed has no effect.
  // GCC warns when a designated initialiser skips a member that has no initialiser, so this one
  // and `setting` carry theirs although the default would do.
  // NOLINTNEXTLINE(readability-redundant-member-init)
  std::vector<EventKind> prefer_events{};
  // `art_metadata.is_virgin`. Her virginity as the draw sees it is this
  // and no `having_sex` or `just_have_sex` row ever
  // (`DrawInput::ever_had_sex`); the first such row ends it with no write.
  bool is_virgin = false;
  // `art_metadata.homesick`: `true`, her home is her base; `false`, she
  // roams; nullopt, no preference. Steers where a trip goes (§5).
  std::optional<bool> homesick = std::nullopt;
  // `art_metadata.sex_addict` as her worlds read it
  // (`Worlds::sex_addict`): `true` or `false` scales `sudden_desire`,
  // `strip`, `streaking` and `just_have_sex`; nullopt leaves them be. Only
  // `true` draws `having_sex` and `masturbating`.
  std::optional<bool> sex_addict = std::nullopt;
  // `art_metadata.setting`: the kinds that do not fit her worlds are
  // never drawn.
  // NOLINTNEXTLINE(readability-redundant-member-init)
  Worlds setting = Worlds();
  // `art_metadata.hygienic` as her worlds read it (`Worlds::hygienic`):
  // `true` or `false` scales the bathing kinds; nullopt leaves them be.
  std::optional<bool> hygienic = std::nullopt;
  // `art_metadata.employed`: scales the work kinds; `Free` never wants to
  // quit a job.
  Employment employed = Employment_default();
  // `art_metadata.moody`: `true` or `false` scales the thirteen conflict
  // kinds; nullopt leaves them be.
  std::optional<bool> moody = std::nullopt;
  // What she is hooked on (`smoking`, `alcoholic`, `drug`, …): the gates
  // on `drinking`, `smoking` and `smoking_weed`. `alcoholic` is read as
  // her worlds read it (`Worlds::alcoholic`).
  Habits habits{};
  // `art_metadata.outdoorsy`: scales the outdoor and indoor kinds.
  Outdoorsy outdoorsy = Outdoorsy_default();
  // `art_metadata.dance`, `naturism`, `risky`: read by the taste roll,
  // not by the draw.
  Taste dance = Taste_default();
  Taste naturism = Taste_default();
  // `risky` as her worlds read it (`Worlds::risky`).
  Taste risky = Taste_default();
  // `art_metadata.reading`: a reply sentence, and what the draw reads on
  // the `reading` life event: three times as likely for `love`, a third as
  // likely for `dislike` (spec 2026-12-08-card-v1-5-persona-keys-weather-
  // rides-and-coat-design.md §2).
  Taste reading = Taste_default();
  // `art_metadata.bet`: a reply sentence, and what the taste roll reads on
  // a `bet` action when it is `love` or `dislike`, ahead of `risky` (spec
  // 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md
  // §2.2).
  Taste bet = Taste_default();
  // `art_metadata.loves_money` as her worlds read it
  // (`Worlds::loves_money`): `true` only for a JSON `true`, or for an
  // absent key in `boom_years`. A reply sentence, and the taste roll reads
  // a `tip` and a `give` of a valuable as `love` (spec 2026-12-08-card-
  // v1-5-persona-keys-weather-rides-and-coat-design.md §2.3).
  bool loves_money = false;
  // `art_metadata.fear_cold`: `true` only for a JSON `true`. A reply
  // sentence, and the taste roll lowers what it reads on `ski_together`
  // and `ski_naked_together` one step (spec 2026-12-08-card-v1-5-persona-
  // keys-weather-rides-and-coat-design.md §2.4). It also keeps a coat on
  // her over the engine's naked line on a dry naked event and in bed, read
  // through the server's `WaterWear` (§8.2).
  bool fear_cold = false;
  // `art_metadata.fear_heat`: `true` only for a JSON `true`. A reply
  // sentence, and the taste roll lowers what it reads on `sauna_together`,
  // `hot_spring_together`, `hot_spring_naked_together` and
  // `sunbathe_together` one step, as a `dislike` where it reads none; the
  // habit roll takes it as a reason to refuse `hotpot_together`; the draw
  // reads `want_hot_spring` and `want_sauna` a third as likely (spec
  // 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md
  // §2, §2.4).
  bool fear_heat = false;
  // `art_metadata.narcissistic`: `true` only for a JSON `true`. A reply
  // sentence, and what the draw reads on the `taking_selfie` life event:
  // three times as likely (spec 2026-12-08-card-v1-5-persona-keys-weather-
  // rides-and-coat-design.md §2).
  bool narcissistic = false;
  // `art_metadata.carsick`: `true` only for a JSON `true`. A reply
  // sentence, and one more sentence in the cue of `on_a_bus`, `on_a_taxi`
  // and `on_a_carriage` (spec 2026-12-09-card-v1-6-1-design.md §5.1). The draw does
  // not read it.
  bool carsick = false;
  // `art_metadata.gaming`: `true` for one of its five platforms,
  // `false` for `none`, nullopt when unset or any other word. A
  // platform weighs the `gaming` life event three times; `none` never
  // draws it (spec 2026-12-09-card-v1-6-1-design.md §5.3).
  std::optional<bool> gamer = std::nullopt;
  // `art_metadata.love_animal` names an animal she loves (`dog`, `cat`,
  // `cow`, `sheep`, `chicken`, `bird`, `penguin` or `monkey`): the
  // `animal_encounter` life event weighs three times (spec
  // 2026-12-09-card-v1-6-1-design.md §5.4).
  bool animal_lover = false;
  // `art_metadata.love_animal` is `bird`: the `bird_encounter` life event
  // weighs three times too (§5.4).
  bool bird_lover = false;
  // `art_metadata.underwear`: a reply sentence, a line for the wardrobe
  // steward, and what the taste roll reads on an `ask_wear` of `underwear`
  // or `lingerie` when it is `love` or `dislike` (spec 2026-12-09-card-v1-6-1-design.md §5.5).
  Taste underwear = Taste_default();
  // `art_metadata.fighting` and `camping`: a reply sentence each, and what
  // the taste roll reads on a `fight_together` or `spar_together` ahead of
  // `risky` when it is `love` or `dislike`, and on a `camp_together`
  // (spec 2026-12-09-world-classes-six-together-actions-leaf-makeup-
  // thunder-design.md §5).
  Taste fighting = Taste_default();
  Taste camping = Taste_default();
  // `art_metadata.decorum`: a reply sentence, a line for the wardrobe
  // steward, and, as `love`, what keeps her dressed while she does her
  // makeup (spec 2026-12-09-world-classes-six-together-actions-leaf-
  // makeup-thunder-design.md §6.2).
  Taste decorum = Taste_default();
  // `art_metadata.lucky`: a reply sentence, and `true` or `false` scales
  // the three mishap kinds (`got_bumped`, `got_lost`, `missed_ride`);
  // nullopt leaves them be (spec 2026-12-10-card-v1-7-composite-worlds-
  // world-system-follows-the-card-and-four-keys-design.md §4).
  std::optional<bool> lucky = std::nullopt;
  // `art_metadata.loves_stealing` as her worlds read it
  // (`Worlds::loves_stealing`): a JSON `true`, or absent in
  // `crime_city`. A reply sentence, and the taste roll reads a
  // `commit_crime_together` as `love`, in place of `risky` (§4).
  bool loves_stealing = false;
  // `art_metadata.sea_activities`, `water`, `tv`, `radio` and `jewelry`
  // (spec 2026-12-13-five-accessories-shoes-six-card-keys-two-worlds-
  // windsurf-five-life-events-served-model-and-card-v1-7-3-design.md §6):
  // a reply sentence each. The draw weighs `want_to_see_sea`, `on_a_boat`
  // and `on_a_cruise` by `sea_activities`, `want_to_play_water` and
  // `want_to_swim` by `water`, `watching_tv` by `tv` and
  // `listening_to_radio` by `radio`: three times for `love`, a third for
  // `dislike`. The taste roll reads `sea_activities` on a surf, a windsurf
  // and a scuba dive ahead of `risky`, `water` on a swim, and `jewelry` on
  // a give of jewellery and on a necklace or earrings she is asked to
  // wear.
  Taste sea_activities = Taste_default();
  Taste water = Taste_default();
  Taste tv = Taste_default();
  Taste radio = Taste_default();
  Taste jewelry = Taste_default();
  // `art_metadata.species` is `robot` or `android`: never draws
  // `pregnancy_scare` or `using_toilet`, and never has a period (spec
  // 2026-11-19-vehicles-actions-species-design.md §5; spec 2026-11-20-
  // together-actions-state-in-picture-and-genome-routes-design.md §4).
  bool machine = false;
  // She has a period (spec 2026-11-24-period-cycle-design.md §4): a female
  // human unless the card says `period: false`, a female of another
  // species that is no machine only when it says `period: true`. The gate
  // on `period` and `period_scare`, and what gives her a cycle.
  bool period = false;

  bool operator==(const PersonaTraits&) const = default;

  // `health` for a persona with a period: what the cycle reads to
  // size it. nullopt for one with no cycle.
  [[nodiscard]] std::optional<Health> cycle_health() const;
};

// Where the kind happens, as `outdoorsy` reads it (spec
// 2026-11-11-outdoorsy-missed-ride-and-accept-ends-incident-design.md
// §4): out in the open air, indoors, or either. Every kind that can
// take her offline is `Neutral`, so the key never moves how often she
// is out of reach.
Place place(EventKind self);

// How far this kind undresses her while it is her foreground, whatever
// the pair (spec 2026-12-09-world-classes-six-together-actions-leaf-
// makeup-thunder-design.md §6.2): half while she changes clothes, half
// while she does her makeup unless her `decorum` is `love`. nullopt for
// every other kind. It reaches her clothing alone, never a label.
std::optional<Undress> dressing_undress(EventKind self, Taste decorum);

// Offline kinds make the persona unreachable while they last
// (spec 2026-10-16-life-events-offline-and-scares-design.md §2). Whether
// `out_shopping` does depends on the persona (spec 2026-10-19-life-events-
// shopping-gatherings-and-ask-for-space-design.md §2.1): a female persona
// goes dark, any other keeps replying.
bool is_offline(EventKind self, const PersonaTraits& persona);

// Whether the kind belongs in a persona's world (spec
// 2026-11-08-strip-and-world-setting-design.md §4): the kinds that need
// modern life fit only `modern`, among them the five modern-life ones
// (`saw_bag`, `saw_clothes`, `out_shopping`, `want_to_quit_job`,
// `admiring_art`; spec 2026-11-24-focused-tone-four-together-actions-
// and-user-gender-design.md §4), `cycling_together` (§6), and
// `disco_together`, `house_viewing_together` and
// `on_high_speed_rail_together` (spec 2026-12-06-together-actions-dances-
// items-habits-and-lucky-color-design.md §2.1) and `on_a_taxi` (spec
// 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §5);
// `on_the_road` fits only `fantasy`, where the vehicles do not exist
// (spec 2026-11-19-vehicles-actions-species-design.md §3), and so do
// `on_a_carriage` (spec 2026-12-08-card-v1-5-persona-keys-weather-rides-
// and-coat-design.md §5) and `fighting_together` (spec 2026-11-23-hot-
// spring-fight-challenge-bet-design.md §5); every other kind fits both.
// `car_buying_together` fits the modern, sci-fi and cyber classes but
// `communist_utopia`, `drowned_world` and `last_train`, and no fantasy
// world (spec 2026-12-09-world-classes-six-together-actions-
// leaf-makeup-thunder-design.md §4.3). The other worlds each have or
// lack each of those twenty-eight kinds (spec 2026-12-09-card-v1-6-1-
// design.md §7.3; spec 2026-12-10-break-up-chemistry-ex-relations-
// seven-actions-and-card-v1-6-2-worlds-design.md §6.1), written as their
// class's base and each world's difference (§2 of the world-classes
// spec); a kind bound to no world fits every world.
// `strip` and `streaking` fit every world that has clothes (spec
// 2026-12-09-unclothed-world-battle-maidens-and-four-wear-styles-
// design.md §2.1), and so does `changing_clothes` (spec 2026-12-09-
// world-classes-six-together-actions-leaf-makeup-thunder-design.md
// §6.1). Of several worlds (spec 2026-12-10-card-v1-7-composite-worlds-
// world-system-follows-the-card-and-four-keys-design.md §2.2), a bound
// kind fits when any place among them has it (`Worlds`), and the four
// clothes kinds (`strip`, `streaking`, `changing_clothes`,
// `saw_clothes`) fit none that holds a world without clothes. Nor does
// `fighting_together` fit any that holds a world without weapons (spec
// 2026-12-10-one-pass-over-the-worlds-the-nature-class-world-rules-four-
// give-items-and-two-life-events-design.md §5.1). A `Setting` converts to
// the `Worlds` of that one world.
bool fits(EventKind self, const Worlds& worlds);

// What a draw reads. It borrows: `persona`, `history` and `allowed` outlive the draw.
struct DrawInput {
  Timestamp now;
  // The month (1–12) of `now` on her clock: `snowing` is drawn only in
  // December, January and February (spec 2026-12-08-card-v1-5-persona-keys-
  // weather-rides-and-coat-design.md §4), and never with `always_raining`
  // among her worlds (spec 2026-12-10-one-pass-over-the-worlds-the-nature-
  // class-world-rules-four-give-items-and-two-life-events-design.md §5.4).
  std::uint32_t month;
  // The persona's needs carried to now; nullopt without a rating.
  std::optional<Needs> needs;
  std::uint8_t intimacy_rung;
  const PersonaTraits* persona;
  // The instance's events, at least `lookback()` back.
  std::span<const PastEvent> history;
  // The kinds the caller allows.
  std::span<const EventKind> allowed;
  // Whether the instance has a row of any kind in `EventKind_SEX`, ever
  // (not bounded by `lookback()`).
  bool ever_had_sex;
  // Whether the session's scopes are romance-compatible
  // (`romance_compatible`): the gate on `strip`.
  bool romance_compatible;
  // The newest `period` and `period_scare` rows started at or before
  // `now`, however old (spec 2026-11-24-period-cycle-design.md §5);
  // `CycleRows{}` for a persona with no period.
  CycleRows cycle;
};

// Three uniform draws in [0, 1): one per stage, one for the length.
struct Rolls {
  double category;
  double kind;
  double duration;

  bool operator==(const Rolls&) const = default;
};

// The kind drawn and how long it lasts.
struct Drawn {
  EventKind kind;
  Duration lasts;

  bool operator==(const Drawn&) const = default;
};

// The kind drawn, or nullopt (§5). Her cycle (spec
// 2026-11-24-period-cycle-design.md §5–§7) enters as `input.cycle`: a
// period under way keeps backgrounds out and the false alarms ruled out as
// a `period` background does, `period` is drawn only without an anchor and
// `period_scare` only in the days before her next period is due.
std::optional<Drawn> draw(const DrawInput& input, Rolls rolls);

// How long `kind` lasts for a uniform `roll` in [0, 1). The table only
// bounds `period` and `period_scare` (for `lookback()`); `draw` sets their
// length from the cycle.
Duration lasts(EventKind kind, double roll);

// How far back a draw, and every under-way read, looks: the longest of all
// cooldowns and all maximum durations.
Duration lookback();

// The kinds whose category is a background, in draw order.
std::vector<EventKind> background_kinds();

// The kinds that take this persona offline: the drawn ones that
// `is_offline`, and `taking_space`, which is written directly and never
// drawn. What a query over stored events asks for.
std::vector<EventKind> offline_kinds(const PersonaTraits& persona);

// Whether a drawn kind is told in a message when it starts (spec
// 2026-10-16-life-events-offline-and-scares-design.md §3.5): every kind that
// is not offline; `busy` and `in_battle` from rung 2, so she says she will be
// away only to someone she is close to, and so does a female persona's
// `out_shopping` (spec 2026-10-19-life-events-shopping-gatherings-and-ask-for-
// space-design.md §2.1); never `asleep`, `away_from_phone`, a gathering, or
// the placed kinds (`EventKind_SPECIAL`).
bool is_told(EventKind kind, std::uint8_t rung, const PersonaTraits& persona);

} // namespace eros::core
