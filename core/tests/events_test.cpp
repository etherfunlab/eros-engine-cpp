// SPDX-License-Identifier: MIT
#include "eros/core/cycle.hpp"
#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"

#include "events_internal.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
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
  const auto append = [&kinds](const auto& range) {
    for (const EventKind k : range) {
      kinds.push_back(k);
    }
  };
  (append(ranges), ...);
  return kinds;
}

constexpr double E = 1e-9;

// `needs_background(a) == needs_background(b)`: a span has no `==`.
bool same_background(EventKind a, EventKind b) {
  const std::optional<std::span<const EventKind>> x = needs_background(a);
  const std::optional<std::span<const EventKind>> y = needs_background(b);
  if (!x || !y) {
    return x.has_value() == y.has_value();
  }
  return std::ranges::equal(*x, *y);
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

// All thirteen conflict kinds.
std::vector<EventKind> conflict() { return chain(WANT_QUARREL, SCOLDED_BY, HIT, GOT_HIT_BY); }

PersonaTraits female() { return PersonaTraits{.female = true, .period = true}; }

PersonaTraits addict(std::optional<bool> sex_addict) {
  return PersonaTraits{.sex_addict = sex_addict};
}

PersonaTraits with_hygienic(std::optional<bool> hygienic) {
  return PersonaTraits{.hygienic = hygienic};
}

PersonaTraits with_employed(Employment employed) { return PersonaTraits{.employed = employed}; }

// `[None, Some(true), Some(false)]`.
constexpr std::array<std::optional<bool>, 3> CARDS{std::nullopt, true, false};

// `Option::unwrap`.
template <class T> T unwrap(const std::optional<T>& value) {
  if (!value) {
    throw std::logic_error("called `Option::unwrap()` on a `None` value");
  }
  return *value;
}

// `Worlds::of(&[...])`: a span does not take a braced list before C++26.
Worlds worlds_of(std::initializer_list<Setting> settings) {
  return Worlds::of(std::span<const Setting>(settings.begin(), settings.size()));
}

// Whether `members()` is callable on a `Worlds` of the value category `Source`: the span views the
// object's own array, so a temporary must be refused.
template <class Source>
constexpr bool kMembersOf = requires(Source&& source) { std::forward<Source>(source).members(); };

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

constexpr std::string_view NO_UNDERWEAR_LINE = "这个世界没有人穿内衣";
constexpr std::string_view NO_OUTERWEAR_LINE =
    "这个世界的人只穿内衣、泳装、浴袍、浴巾或性感睡衣，不穿外衣";
constexpr std::string_view LEAF_CLOTHES_LINE = "这个世界的衣服只有树叶做的";
constexpr std::string_view NATURE_LINE = "她生活在大自然里：穿着耐用、方便干活，跟着天气和时令走";

// The seven places of the nature class (§4.2).
constexpr std::array<Setting, 7> NATURE_PLACES{
    Setting::Nature,   Setting::Steppe,       Setting::Seaside, Setting::RemoteIsland,
    Setting::WildWest, Setting::DrownedWorld, Setting::Frozen,
};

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

// Spec 2026-11-19-vehicles-actions-species-design.md §2.
constexpr auto VEHICLES =
    std::to_array<std::tuple<EventKind, std::string_view, std::int64_t, std::int64_t>>({
        {OnABoat, "on_a_boat", 1, 2},
        {OnACruise, "on_a_cruise", 2, 4},
        {OnABus, "on_a_bus", 2, 4},
        {OnATrain, "on_a_train", 2, 4},
        {OnAPlane, "on_a_plane", 2, 4},
        {Driving, "driving", 1, 3},
    });

Timestamp now() {
  const auto value = Timestamp::with_ymd_and_hms(2026, 10, 15, 12, 0, 0);
  if (!value) {
    throw std::logic_error("No such local time");
  }
  return *value;
}

PastEvent past(EventKind kind, int started_hours_ago, int lasts_hours) {
  const Timestamp started_at = now() - Duration::hours(started_hours_ago);
  return PastEvent{
      .kind = kind,
      .started_at = started_at,
      .ends_at = started_at + Duration::hours(lasts_hours),
  };
}

// `kind` started `started` minutes ago and lasting `lasts` minutes.
PastEvent past_minutes(EventKind kind, std::int64_t started, std::int64_t lasts) {
  const Timestamp started_at = now() - Duration::minutes(started);
  return PastEvent{
      .kind = kind,
      .started_at = started_at,
      .ends_at = started_at + Duration::minutes(lasts),
  };
}

Rolls rolls(double category, double kind) {
  return Rolls{.category = category, .kind = kind, .duration = 0.0};
}

std::optional<Needs> needs(NeedLevel emotional) {
  return Needs{
      .social = NeedLevel::Mid,
      .emotional = emotional,
      .outing = NeedLevel::Mid,
      .indulgence = NeedLevel::Mid,
  };
}

// `.map(|d| d.kind)`.
std::optional<EventKind> drawn_kind(const std::optional<Drawn>& drawn) {
  if (!drawn) {
    return std::nullopt;
  }
  return drawn->kind;
}

std::optional<EventKind> pick_with(const PersonaTraits& persona, std::optional<Needs> needs,
                                   std::uint8_t rung, std::span<const PastEvent> history,
                                   std::span<const EventKind> allowed, Rolls r) {
  return drawn_kind(draw(
      DrawInput{
          .now = now(),
          .month = now().month(),
          .needs = needs,
          .intimacy_rung = rung,
          .persona = &persona,
          .history = history,
          .allowed = allowed,
          .ever_had_sex = false,
          .romance_compatible = false,
          .cycle = CycleRows(),
      },
      r));
}

// `pick_with` for a female persona whose pair is romance-compatible.
std::optional<EventKind> pick_romantic(std::uint8_t rung, std::span<const EventKind> allowed,
                                       Rolls r) {
  const PersonaTraits persona = female();
  return drawn_kind(draw(
      DrawInput{
          .now = now(),
          .month = now().month(),
          .needs = std::nullopt,
          .intimacy_rung = rung,
          .persona = &persona,
          .history = {},
          .allowed = allowed,
          .ever_had_sex = false,
          .romance_compatible = true,
          .cycle = CycleRows(),
      },
      r));
}

// `draw` for `persona` at rung 3 in a romance-compatible pair: every gate of the clothes kinds
// open.
std::optional<EventKind> pick_romantic_as(const PersonaTraits& persona,
                                          std::span<const EventKind> allowed) {
  return drawn_kind(draw(
      DrawInput{
          .now = now(),
          .month = now().month(),
          .needs = std::nullopt,
          .intimacy_rung = 3,
          .persona = &persona,
          .history = {},
          .allowed = allowed,
          .ever_had_sex = false,
          .romance_compatible = true,
          .cycle = CycleRows(),
      },
      rolls(0.0, 0.0)));
}

// A female persona at rung 3 without needs: every gate open.
std::optional<EventKind> pick(std::span<const PastEvent> history,
                              std::span<const EventKind> allowed, Rolls r) {
  return pick_with(female(), std::nullopt, 3, history, allowed, r);
}

// A draw for `persona` with no needs, handed the cycle rows.
std::optional<Drawn> draw_cycle(const PersonaTraits& persona, const CycleRows& cycle,
                                std::span<const PastEvent> history,
                                std::span<const EventKind> allowed, std::uint8_t rung, Rolls r) {
  return draw(
      DrawInput{
          .now = now(),
          .month = now().month(),
          .needs = std::nullopt,
          .intimacy_rung = rung,
          .persona = &persona,
          .history = history,
          .allowed = allowed,
          .ever_had_sex = false,
          .romance_compatible = false,
          .cycle = cycle,
      },
      r);
}

// The anchor row: a three-day `period` that started `hours_ago`.
PastEvent anchor(int hours_ago) { return past(Period, hours_ago, 72); }

// An anchor whose next due moment is `now() + 24h`: inside the scare window.
PastEvent due_tomorrow() { return anchor(27 * 24); }

// An anchor whose period 1 started an hour ago: a derived period is under way.
PastEvent on_period() { return anchor((28 * 24) + 1); }

// The cycle rows of an instance whose only row is `anchor`.
CycleRows cycle_of(const PastEvent& anchor) {
  return CycleRows{.period = anchor, .scare = std::nullopt};
}

// The kinds added after the v2 kinds; tests pinned to the weights of those draw from `earlier()`.
constexpr std::array<EventKind, 62> ADDED{
    WatchingTv,
    ListeningToRadio,
    ReadingNewspaper,
    WantToPlayWater,
    WantToSwim,
    FlashOfInspiration,
    Creating,
    Thundering,
    DoingMakeup,
    ChangingClothes,
    Raining,
    Snowing,
    OnATaxi,
    OnACarriage,
    UsingToilet,
    OnABoat,
    OnACruise,
    OnABus,
    OnATrain,
    OnAPlane,
    Driving,
    MissedRide,
    GotLost,
    Drinking,
    Smoking,
    SmokingWeed,
    JustHaveSex,
    Masturbating,
    BirdEncounter,
    ExWantsBack,
    WantToQuitJob,
    PonderingLife,
    Streaking,
    WantToSeeSea,
    WantHotSpring,
    WantSauna,
    PeriodScare,
    PregnancyScare,
    Busy,
    InBattle,
    Asleep,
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
    OutShopping,
    BrosGathering,
    SisGathering,
    AdmiringScenery,
    AdmiringArt,
    TakingSelfie,
    OnTheRoad,
    WatchingShow,
    HavingSex,
    WantToGoOut,
    WantToGoHome,
};

std::vector<EventKind> earlier() {
  std::vector<EventKind> kinds;
  for (const EventKind k : EventKind_ALL) {
    if (!std::ranges::contains(ADDED, k)) {
      kinds.push_back(k);
    }
  }
  return kinds;
}

// A draw with no history for `persona`, with or without a `having_sex` row ever.
std::optional<EventKind> pick_ever(const PersonaTraits& persona, bool ever_had_sex,
                                   std::span<const EventKind> allowed, Rolls r) {
  return drawn_kind(draw(
      DrawInput{
          .now = now(),
          .month = now().month(),
          .needs = std::nullopt,
          .intimacy_rung = 3,
          .persona = &persona,
          .history = {},
          .allowed = allowed,
          .ever_had_sex = ever_had_sex,
          .romance_compatible = false,
          .cycle = CycleRows(),
      },
      r));
}

std::optional<Needs> rated(NeedLevel outing, NeedLevel indulgence, NeedLevel emotional) {
  return Needs{
      .social = NeedLevel::Mid,
      .emotional = emotional,
      .outing = outing,
      .indulgence = indulgence,
  };
}

// A draw in `month` on her clock for `persona` at rung 3 with no needs, every other input
// permissive.
std::optional<EventKind> draw_in_month(std::uint32_t month, const PersonaTraits& persona,
                                       std::span<const PastEvent> history,
                                       std::span<const EventKind> allowed, Rolls r) {
  return drawn_kind(draw(
      DrawInput{
          .now = now(),
          .month = month,
          .needs = std::nullopt,
          .intimacy_rung = 3,
          .persona = &persona,
          .history = history,
          .allowed = allowed,
          .ever_had_sex = false,
          .romance_compatible = true,
          .cycle = CycleRows(),
      },
      r));
}

template <class T> Json to_value(const T& value) { return Json(value); }

} // namespace

TEST_CASE("events::max_hours wraps at the top of i64 as Rust's release build does") {
  constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
  // `(m + 59) / 60`, with the sum wrapped to a negative number from `i64::MAX - 58` up.
  REQUIRE(max_hours(Lasts{Lasts::Minutes(kMax)}) == -153722867280912929);
  REQUIRE(max_hours(Lasts{Lasts::Minutes(kMax - 58)}) == -153722867280912930);
  REQUIRE(max_hours(Lasts{Lasts::Minutes(kMax - 59)}) == 153722867280912930);
  REQUIRE(max_hours(Lasts{Lasts::Minutes(90)}) == 2);
  REQUIRE(max_hours(Lasts{Lasts::Minutes(30)}) == 1);
  REQUIRE(max_hours(Lasts{Lasts::Hours(2, 7)}) == 7);
}

TEST_CASE("events::Worlds::members returns a view into the object, so a temporary is refused") {
  static_assert(kMembersOf<const Worlds&> && kMembersOf<Worlds&>);
  static_assert(!kMembersOf<Worlds> && !kMembersOf<const Worlds>);
  const Worlds worlds = worlds_of({Setting::Seaside, Setting::Modern});
  const std::span<const Setting> members = worlds.members();
  REQUIRE(members.size() == 2);
  REQUIRE(members[0] == Setting::Seaside);
}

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
    const Value card = std::string{key};
    REQUIRE(Worlds::from_card(&card) == std::nullopt);
    // Beside a world that stayed it is dropped, as any unknown key is.
    const Value beside = Value::array({"shang", std::string{key}});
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
    REQUIRE(std::abs(f(AnimalEncounter, p) - animal) < E);
    REQUIRE(std::abs(f(BirdEncounter, p) - bird) < E);
    REQUIRE(std::abs(f(Reading, p) - 1.0) < E);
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

TEST_CASE("events::sex_addict_scales_strip") {
  const auto with = [](std::optional<bool> sex_addict) {
    return PersonaTraits{.sex_addict = sex_addict};
  };
  REQUIRE(sex_addict_factor(Strip, with(true)) == 3.0);
  REQUIRE(sex_addict_factor(Strip, with(false)) == 1.0 / 3.0);
  REQUIRE(sex_addict_factor(Strip, with(std::nullopt)) == 1.0);
}

TEST_CASE("events::the_former_stamina_and_hunger_kinds_do_not_scale") {
  for (const NeedLevel level : {NeedLevel::Low, NeedLevel::High}) {
    const Needs n{.social = level, .emotional = level, .outing = level, .indulgence = level};
    for (const EventKind k :
         {TempWork, WorkingOut, Unwell, Sick, Bathing, Asleep, WantHotSpring, WantSauna}) {
      REQUIRE(needs_factor(k, &n) == 1.0);
    }
  }
}

TEST_CASE("events::the_eight_factors_follows_and_rule_outs") {
  const Needs mid{
      .social = NeedLevel::Mid,
      .emotional = NeedLevel::Mid,
      .outing = NeedLevel::Mid,
      .indulgence = NeedLevel::Mid,
  };
  const Needs outing_high{
      .social = mid.social,
      .emotional = mid.emotional,
      .outing = NeedLevel::High,
      .indulgence = mid.indulgence,
  };
  REQUIRE(needs_factor(WantToSeeSea, &outing_high) == 2.0);
  REQUIRE(needs_factor(WantToSeeSea, &mid) == 1.0);
  REQUIRE(sex_addict_factor(Streaking, addict(true)) == 3.0);
  REQUIRE(sex_addict_factor(Streaking, addict(false)) == 1.0 / 3.0);
  const auto follow_pairs = std::to_array<std::pair<EventKind, EventKind>>({
      {ExMessage, ExWantsBack},
      {Breakup, ExWantsBack},
      {ScoldedBySuperior, WantToQuitJob},
      {ScoldedByClient, WantToQuitJob},
      {TempWork, WantToQuitJob},
      {Breakup, PonderingLife},
      {WantQuarrel, PonderingLife},
      {WantQuarrelStranger, PonderingLife},
      {WantQuarrelSuperior, PonderingLife},
      {WantQuarrelClient, PonderingLife},
      {WantToQuitJob, PonderingLife},
      {PonderingLife, WantToSeeSea},
  });
  for (const auto& [prior, kind] : follow_pairs) {
    REQUIRE(follows(prior, kind));
  }
  for (const EventKind bg : {Hospitalized, PostSurgery}) {
    REQUIRE((rules_out(bg, BirdEncounter) && rules_out(bg, Streaking)));
    for (const EventKind k :
         {ExWantsBack, WantToQuitJob, PonderingLife, WantToSeeSea, WantHotSpring, WantSauna}) {
      REQUIRE(!rules_out(bg, k));
    }
  }
}

TEST_CASE("events::every_kind_has_its_place") {
  const auto outdoor = std::to_array<EventKind>({
      PoliceEncounter,   AnimalEncounter,
      OnTheWay,          GotBumped,
      AdmiringScenery,   BirdEncounter,
      WantToSeeSea,      WantHotSpring,
      WantToPlayWater,   GotLost,
      MissedRide,        OnTheRoad,
      WantToGoOut,       OnABoat,
      OnACruise,         OnABus,
      OnATrain,          OnAPlane,
      Driving,           OnATaxi,
      OnACarriage,       WantQuarrelStranger,
      ScoldedByStranger, HitStranger,
      GotHitByStranger,
  });
  const auto indoor = std::to_array<EventKind>({
      Showering,
      Bathing,
      WantQuarrelSuperior,
      WantQuarrelClient,
      ScoldedBySuperior,
      ScoldedByClient,
      HitSuperior,
      HitClient,
      GotHitBySuperior,
      GotHitByClient,
      AdmiringArt,
      WantSauna,
      Reading,
      Gaming,
      WantToGoHome,
      UsingToilet,
      DoingMakeup,
      ChangingClothes,
      Creating,
      WatchingTv,
  });
  for (const EventKind k : every()) {
    Place want = Place::Neutral;
    if (std::ranges::contains(outdoor, k)) {
      want = Place::Outdoor;
    } else if (std::ranges::contains(indoor, k)) {
      want = Place::Indoor;
    }
    REQUIRE(place(k) == want);
  }
}

TEST_CASE("events::offline_kinds_are_neutral") {
  for (const EventKind k : EventKind_ALL) {
    if (may_be_offline(k)) {
      REQUIRE(place(k) == Place::Neutral);
    }
  }
}

TEST_CASE("events::the_outdoorsy_factor") {
  const auto with = [](Outdoorsy outdoorsy) { return PersonaTraits{.outdoorsy = outdoorsy}; };
  const PersonaTraits out = with(Outdoorsy::Outdoor);
  const PersonaTraits neutral = with(Outdoorsy::Neutral);
  const PersonaTraits ind = with(Outdoorsy::Indoor);
  REQUIRE(outdoorsy_factor(AnimalEncounter, out) == 3.0);
  REQUIRE(outdoorsy_factor(Reading, out) == 1.0 / 3.0);
  REQUIRE(outdoorsy_factor(WantQuarrel, out) == 1.0);
  REQUIRE(outdoorsy_factor(AnimalEncounter, ind) == 1.0 / 3.0);
  REQUIRE(outdoorsy_factor(Reading, ind) == 3.0);
  REQUIRE(outdoorsy_factor(WantQuarrel, ind) == 1.0);
  for (const EventKind k : {AnimalEncounter, Reading, WantQuarrel}) {
    REQUIRE(outdoorsy_factor(k, neutral) == 1.0);
  }
  REQUIRE(Outdoorsy_default() == Outdoorsy::Neutral);
  REQUIRE(Outdoorsy_parse("outdoor") == Outdoorsy::Outdoor);
  REQUIRE(Outdoorsy_parse("neutral") == Outdoorsy::Neutral);
  REQUIRE(Outdoorsy_parse("indoor") == Outdoorsy::Indoor);
  REQUIRE(Outdoorsy_parse("yes") == std::nullopt);
}

TEST_CASE("events::moody_scales_the_conflict_kinds") {
  const auto with = [](std::optional<bool> moody) { return PersonaTraits{.moody = moody}; };
  for (const EventKind k : {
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
       }) {
    REQUIRE(moody_factor(k, with(true)) == 3.0);
    REQUIRE(moody_factor(k, with(false)) == 1.0 / 3.0);
    REQUIRE(moody_factor(k, with(std::nullopt)) == 1.0);
  }
  for (const EventKind k : {GotBumped, Irritable, Reading}) {
    REQUIRE(moody_factor(k, with(true)) == 1.0);
  }
}

// Spec 2026-12-04-conflict-events-by-target-design.md §4.3: `mid` kinds only, so the three
// `got_hit_by_*` and not the three `hit_*`.
TEST_CASE("events::prefer_events_reaches_the_got_hit_kinds_only") {
  const PersonaTraits fan{.prefer_events = chain(GOT_HIT_BY, HIT)};
  for (const EventKind k : GOT_HIT_BY) {
    REQUIRE(preference_factor(k, fan) == PREFERENCE_FACTOR);
  }
  for (const EventKind k : HIT) {
    REQUIRE(preference_factor(k, fan) == 1.0);
  }
}

TEST_CASE("events::employment_parses_its_three_values") {
  REQUIRE(Employment_parse("free") == Employment::Free);
  REQUIRE(Employment_parse("part_time") == Employment::PartTime);
  REQUIRE(Employment_parse("full_time") == Employment::FullTime);
  REQUIRE(Employment_parse("retired") == std::nullopt);
  REQUIRE(Employment_default() == Employment::PartTime);
}

TEST_CASE("events::the_habit_kinds_need_their_habit") {
  const auto with = [](const Habits& habits) { return PersonaTraits{.habits = habits}; };
  const std::optional<bool> on = true;
  const auto cases = std::to_array<std::pair<EventKind, Habits>>({
      {Drinking, Habits{.alcoholic = on}},
      {Smoking, Habits{.smoking = on}},
      {SmokingWeed, Habits{.drug = on}},
  });
  for (const auto& [k, habits] : cases) {
    REQUIRE(passes_gate(k, 0, with(habits), false));
    REQUIRE(!passes_gate(k, 5, PersonaTraits{}, true));
    const Habits off{.smoking = false, .alcoholic = false, .drug = false};
    REQUIRE(!passes_gate(k, 5, with(off), true));
  }
  const Needs high{
      .social = NeedLevel::Mid,
      .emotional = NeedLevel::Mid,
      .outing = NeedLevel::Mid,
      .indulgence = NeedLevel::High,
  };
  for (const EventKind k : {Drinking, Smoking, SmokingWeed}) {
    REQUIRE(indulgence_factor(k, &high) == 3.0);
  }
}

TEST_CASE("events::just_have_sex_is_told_from_rung_3") {
  const PersonaTraits p;
  REQUIRE(!passes_gate(JustHaveSex, 2, p, false));
  REQUIRE(passes_gate(JustHaveSex, 3, p, false));
  REQUIRE(sex_addict_factor(JustHaveSex, addict(true)) == 3.0);
  REQUIRE(sex_addict_factor(JustHaveSex, addict(false)) == 1.0 / 3.0);
  const PersonaTraits virgin{.is_virgin = true};
  REQUIRE(prior_factor(JustHaveSex, virgin, false) == UNLIKELY_FACTOR);
  REQUIRE(prior_factor(JustHaveSex, virgin, true) == 1.0);
  for (const EventKind prior : {ExMessage, SuddenDesire, Strip}) {
    REQUIRE(follows(prior, JustHaveSex));
  }
  REQUIRE(follows(JustHaveSex, PregnancyScare));
  REQUIRE(follows(SuddenDesire, Masturbating));
}

TEST_CASE("events::the_rule_outs_of_the_new_kinds") {
  for (const EventKind bg : {Hospitalized, PostSurgery}) {
    for (const EventKind k : {GotLost, Drinking, Smoking, SmokingWeed, JustHaveSex}) {
      REQUIRE(rules_out(bg, k));
    }
    REQUIRE(!rules_out(bg, Masturbating));
  }
  REQUIRE(rules_out(TravelingTogether, JustHaveSex));
  REQUIRE(!rules_out(TravelingTogether, GotLost));
}

// Spec 2026-12-04-conflict-events-by-target-design.md §4.1.
TEST_CASE("events::the_conflict_kinds_take_their_rules") {
  using enum EventCategory;
  using enum Place;
  const double q = 0.25;
  const double s = 1.0 / 3.0;
  const double h = 1.0 / 6.0;
  const auto cases = std::to_array<
      std::tuple<EventKind, std::string_view, EventCategory, double, std::int64_t, Place>>({
      {WantQuarrel, "want_quarrel", Short, q, 48, Neutral},
      {WantQuarrelStranger, "want_quarrel_stranger", Short, q, 48, Outdoor},
      {WantQuarrelSuperior, "want_quarrel_superior", Short, q, 48, Indoor},
      {WantQuarrelClient, "want_quarrel_client", Short, q, 48, Indoor},
      {ScoldedByStranger, "scolded_by_stranger", Short, s, 72, Outdoor},
      {ScoldedBySuperior, "scolded_by_superior", Short, s, 72, Indoor},
      {ScoldedByClient, "scolded_by_client", Short, s, 72, Indoor},
      {HitStranger, "hit_stranger", Short, h, 14 * DAY, Outdoor},
      {HitSuperior, "hit_superior", Short, h, 14 * DAY, Indoor},
      {HitClient, "hit_client", Short, h, 14 * DAY, Indoor},
      {GotHitByStranger, "got_hit_by_stranger", Mid, h, 14 * DAY, Outdoor},
      {GotHitBySuperior, "got_hit_by_superior", Mid, h, 14 * DAY, Indoor},
      {GotHitByClient, "got_hit_by_client", Mid, h, 14 * DAY, Indoor},
  });
  for (const auto& [k, name, want_category, weight, cooldown, want_place] : cases) {
    REQUIRE(as_str(k) == name);
    REQUIRE(EventKind_parse(name) == k);
    REQUIRE(std::ranges::contains(EventKind_ALL, k));
    REQUIRE(category(k) == want_category);
    REQUIRE(std::abs(rule(k).weight - weight) < E);
    REQUIRE(rule(k).cooldown_hours == cooldown);
    REQUIRE(place(k) == want_place);
    REQUIRE((fits(k, Setting::Modern) && fits(k, Setting::Fantasy)));
  }
  REQUIRE(conflict().size() == 13);
  REQUIRE(EventKind_ALL.size() == 92);
}

// Spec 2026-12-09-world-classes-six-together-actions-leaf-makeup-thunder-design.md §6.2: half
// undone while she changes, whatever her `decorum`; while she does her makeup unless it is `love`;
// no other kind. The labels stay plain: no fkk undress.
TEST_CASE("events::decorum_love_keeps_her_dressed_only_for_makeup") {
  for (const Taste decorum : {Taste::Love, Taste::Neutral, Taste::Dislike}) {
    REQUIRE(dressing_undress(ChangingClothes, decorum) == Undress::Half);
    const std::optional<Undress> makeup =
        decorum != Taste::Love ? std::optional<Undress>{Undress::Half} : std::nullopt;
    REQUIRE(dressing_undress(DoingMakeup, decorum) == makeup);
    for (const EventKind k : {Reading, Showering, JoggingTogether, Strip}) {
      REQUIRE(dressing_undress(k, decorum) == std::nullopt);
    }
  }
  for (const EventKind k : {DoingMakeup, ChangingClothes}) {
    for (const bool compatible : {true, false}) {
      REQUIRE(undressed_by_fkk(k, true, compatible) == std::nullopt);
    }
  }
}

// Spec 2026-12-09-world-classes-six-together-actions-leaf-makeup-thunder-design.md §6.1: she
// changes clothes only where there are clothes; she does her makeup everywhere.
TEST_CASE("events::changing_clothes_needs_clothes") {
  for (const Setting s : Setting_ALL) {
    REQUIRE(fits(ChangingClothes, s) == has_clothes(s));
    REQUIRE(fits(DoingMakeup, s));
  }
}

// Spec 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §2: `reading` weighs
// `reading`, `narcissistic` weighs `taking_selfie`, `fear_heat` weighs the two kinds that go into
// the heat.
TEST_CASE("events::the_trait_factors") {
  const auto with = [](Taste reading, bool narcissistic, bool fear_heat) {
    return PersonaTraits{.reading = reading, .fear_heat = fear_heat, .narcissistic = narcissistic};
  };
  const double third = 1.0 / PREFERENCE_FACTOR;
  const auto f = trait_factor;
  REQUIRE(std::abs(f(Reading, with(Taste::Love, false, false)) - 3.0) < E);
  REQUIRE(std::abs(f(Reading, with(Taste::Dislike, false, false)) - third) < E);
  REQUIRE(std::abs(f(Reading, with(Taste::Neutral, false, false)) - 1.0) < E);
  REQUIRE(std::abs(f(TakingSelfie, with(Taste::Neutral, true, false)) - 3.0) < E);
  REQUIRE(std::abs(f(TakingSelfie, with(Taste::Neutral, false, false)) - 1.0) < E);
  for (const EventKind k : {WantHotSpring, WantSauna}) {
    REQUIRE(std::abs(f(k, with(Taste::Neutral, false, true)) - third) < E);
    REQUIRE(std::abs(f(k, with(Taste::Neutral, false, false)) - 1.0) < E);
  }
  // Each key moves only its own kinds, and a default card moves none.
  const PersonaTraits all = with(Taste::Love, true, true);
  const PersonaTraits dislikes = with(Taste::Dislike, true, true);
  for (const EventKind k : every()) {
    REQUIRE(std::abs(f(k, PersonaTraits{}) - 1.0) < E);
    if (k != Reading && k != TakingSelfie && k != WantHotSpring && k != WantSauna) {
      REQUIRE(std::abs(f(k, all) - 1.0) < E);
      REQUIRE(std::abs(f(k, dislikes) - 1.0) < E);
    }
  }
  // The keys do not cross: `narcissistic` leaves `reading` alone, and `reading: love` leaves the
  // selfie and the heat alone.
  REQUIRE(std::abs(f(Reading, with(Taste::Neutral, true, true)) - 1.0) < E);
  REQUIRE(std::abs(f(TakingSelfie, with(Taste::Love, false, true)) - 1.0) < E);
  REQUIRE(std::abs(f(WantSauna, with(Taste::Love, true, false)) - 1.0) < E);
}

TEST_CASE("events::using_toilet_has_no_follow_on") {
  for (const EventKind k : every()) {
    REQUIRE(!follows(k, UsingToilet));
    REQUIRE(!follows(UsingToilet, k));
  }
}

TEST_CASE("events::cycle_health_is_the_health_of_a_persona_with_a_period") {
  REQUIRE(PersonaTraits{}.cycle_health() == std::nullopt);
  for (const Health health : {Health::Weak, Health::Normal, Health::Strong}) {
    const PersonaTraits traits{.health = health, .period = true};
    REQUIRE(traits.cycle_health() == health);
    const PersonaTraits none{.health = health};
    REQUIRE(none.cycle_health() == std::nullopt);
  }
}

TEST_CASE("events::the_dance_taste_reads_its_three_values") {
  REQUIRE(Taste_parse("love") == Taste::Love);
  REQUIRE(Taste_parse("neutral") == Taste::Neutral);
  REQUIRE(Taste_parse("dislike") == Taste::Dislike);
  for (const std::string_view other : {"LOVE", "like", "hate", ""}) {
    REQUIRE(Taste_parse(other) == std::nullopt);
  }
  REQUIRE(Taste_default() == Taste::Neutral);
  REQUIRE(PersonaTraits{}.dance == Taste::Neutral);
  REQUIRE(PersonaTraits{}.naturism == Taste::Neutral);
  REQUIRE(PersonaTraits{}.risky == Taste::Neutral);
}

// Spec 2026-12-10-card-v1-7-composite-worlds-world-system-follows-the-card-and-four-keys-design.md
// §2.1.
TEST_CASE("events::worlds_read_a_string_or_an_array") {
  const auto read = [](const Value& v) { return Worlds::from_card(&v); };
  const auto world = [](Setting s) { return std::optional<Worlds>{Worlds(s)}; };
  // A string names one world, as an absent or unknown one names none.
  REQUIRE(read(Value("fantasy")) == world(Setting::Fantasy));
  REQUIRE(read(Value("modern")) == world(Setting::Modern));
  REQUIRE(read(Value("outer_space")) == std::nullopt);
  REQUIRE(read(Value("Fantasy")) == std::nullopt);
  REQUIRE(Worlds::from_card(nullptr) == std::nullopt);
  for (const Value& wrong :
       {Value(7), Value(true), Value(nullptr), Value::object({{"a", "modern"}})}) {
    REQUIRE(read(wrong) == std::nullopt);
  }
  // An array names two to five, in the card's order.
  const Worlds two = unwrap(read(Value::array({"shang", "unclothed"})));
  REQUIRE(members_of(two) == std::vector<Setting>{Setting::Shang, Setting::Unclothed});
  REQUIRE(two != unwrap(read(Value::array({"unclothed", "shang"}))));
  const Worlds five =
      unwrap(read(Value::array({"shang", "unclothed", "dream", "paleolithic", "modern"})));
  REQUIRE(members_of(five) == std::vector<Setting>{
                                  Setting::Shang,
                                  Setting::Unclothed,
                                  Setting::Dream,
                                  Setting::Paleolithic,
                                  Setting::Modern,
                              });
  // Unknown keys, non-strings and repeats are dropped.
  REQUIRE(read(Value::array({
              "shang",
              "pokemon",
              7,
              nullptr,
              "shang",
              Value::array({"dream"}),
              "Dream",
              "unclothed",
              "shang",
          })) == std::optional<Worlds>{two});
  // More than five places: the first five places that remain, with the premises beside them (spec
  // 2026-12-12-worlds-into-premises-eight-premises-card-v1-7-2-and-event-cue-absence-design.md
  // §6).
  REQUIRE(members_of(unwrap(read(Value::array({
              "shang",
              "nowhere",
              "unclothed",
              "dream",
              "shang",
              "paleolithic",
              "modern",
              "fantasy",
              "space",
          })))) == std::vector<Setting>{
                       Setting::Shang,
                       Setting::Unclothed,
                       Setting::Dream,
                       Setting::Paleolithic,
                       Setting::Modern,
                       Setting::Fantasy,
                   });
  // One left is that world, exactly as the string reads.
  for (const std::string s : {"fantasy", "modern", "unclothed"}) {
    REQUIRE(read(Value::array({s})) == read(Value(s)));
    REQUIRE(read(Value::array({s, "nowhere", s, 3})) == read(Value(s)));
  }
  // None left names no world: she lives in `modern`.
  for (const Value& empty : {
           Value::array(),
           Value::array({"nowhere"}),
           Value::array({1, nullptr, Value::array({"modern"})}),
       }) {
    REQUIRE(read(empty) == std::nullopt);
  }
  REQUIRE(Worlds() == Worlds(Setting::Modern));
  REQUIRE(members_of(Worlds()) == std::vector<Setting>{Setting::Modern});
  REQUIRE(worlds_of({}) == Worlds());
  REQUIRE(PersonaTraits{}.setting == Worlds(Setting::Modern));
}

// §7, no change for a single world: each world, alone or repeated, fits exactly the kinds its own
// lists give it.
TEST_CASE("events::a_single_world_fits_what_its_own_lists_give_it") {
  for (const Setting s : Setting_ALL) {
    const Worlds alone = worlds_of({s});
    REQUIRE(alone == Worlds(s));
    REQUIRE(worlds_of({s, s, s}) == alone);
    REQUIRE(members_of(alone) == std::vector<Setting>{s});
    REQUIRE(alone.has_clothes() == has_clothes(s));
    REQUIRE(alone.has_toilets() == has_toilets(s));
    for (const std::optional<bool> card : CARDS) {
      REQUIRE(alone.hygienic(card) == hygienic(s, card));
      REQUIRE(alone.loves_money(card) == loves_money(s, card));
    }
    for (const EventKind k : every()) {
      const bool own = (k == Strip || k == Streaking || k == ChangingClothes)
                           ? has_clothes(s)
                           : !std::ranges::contains(WORLD_BOUND, k) || has_bound(s, k);
      REQUIRE(fits(k, s) == own);
      REQUIRE(fits(k, alone) == own);
    }
  }
}

// §2.2: what a world gives a card key holds with that world among the members, and is absent
// without it.
TEST_CASE("events::any_member_gives_its_reading_of_a_card_key") {
  const std::array<Worlds, 2> outbreak{
      worlds_of({Setting::Modern, Setting::Outbreak}),
      worlds_of({Setting::Outbreak, Setting::Fantasy, Setting::Dream}),
  };
  for (const Worlds& worlds : outbreak) {
    REQUIRE(worlds.hygienic(std::nullopt) == true);
    REQUIRE(worlds.hygienic(true) == true);
    REQUIRE(worlds.hygienic(false) == false);
    for (const std::optional<bool> card : CARDS) {
      REQUIRE(worlds.loves_money(card) == (card == true));
    }
  }
  const std::array<Worlds, 2> boom_years{
      worlds_of({Setting::Modern, Setting::BoomYears}),
      worlds_of({Setting::BoomYears, Setting::Cyberpunk, Setting::Dream}),
  };
  for (const Worlds& worlds : boom_years) {
    REQUIRE(worlds.loves_money(std::nullopt));
    REQUIRE(worlds.loves_money(true));
    REQUIRE(!worlds.loves_money(false));
    for (const std::optional<bool> card : CARDS) {
      REQUIRE(worlds.hygienic(card) == card);
    }
  }
  const Worlds both = worlds_of({Setting::BoomYears, Setting::Outbreak});
  REQUIRE(both.hygienic(std::nullopt) == true);
  REQUIRE(both.loves_money(std::nullopt));
  const Worlds neither = worlds_of({Setting::Modern, Setting::Fantasy, Setting::Unclothed});
  REQUIRE(neither.hygienic(std::nullopt) == std::nullopt);
  REQUIRE(!neither.loves_money(std::nullopt));
}

// Spec 2026-12-10-one-pass-over-the-worlds-the-nature-class-world-rules-four-give-items-and-two-
// life-events-design.md §5.1: firearms are missing from `no_firearms` and from `atlantis`, weapons
// from `atlantis` alone, and any member's lack holds for them all.
TEST_CASE("events::two_worlds_lack_firearms_and_one_all_weapons") {
  for (const Setting s : Setting_ALL) {
    REQUIRE(has_firearms(s) == (s != Setting::NoFirearms && s != Setting::Atlantis));
    REQUIRE(has_weapons(s) == (s != Setting::Atlantis));
    const Worlds alone = s;
    REQUIRE(alone.has_firearms() == has_firearms(s));
    REQUIRE(alone.has_weapons() == has_weapons(s));
  }
  using Has = bool (Worlds::*)() const;
  const auto cases = std::to_array<std::pair<Setting, Has>>({
      {Setting::NoFirearms, &Worlds::has_firearms},
      {Setting::Atlantis, &Worlds::has_firearms},
      {Setting::Atlantis, &Worlds::has_weapons},
  });
  for (const auto& [lacking, has] : cases) {
    const std::array<Worlds, 3> lacks{
        worlds_of({Setting::Modern, lacking}),
        worlds_of({lacking, Setting::Dream}),
        worlds_of({Setting::Fantasy, Setting::WartimeSpy, lacking}),
    };
    for (const Worlds& worlds : lacks) {
      REQUIRE(!(worlds.*has)());
    }
  }
  const Worlds plain = worlds_of({Setting::Modern, Setting::Fantasy, Setting::WartimeSpy});
  REQUIRE((plain.has_firearms() && plain.has_weapons()));
  // A world without firearms still has weapons.
  REQUIRE(has_weapons(Setting::NoFirearms));
  REQUIRE(worlds_of({Setting::Fantasy, Setting::NoFirearms}).has_weapons());
}

// §5.3, §4.3: the steward's line of each of the three clothing premises and of every nature place;
// no other world has one.
TEST_CASE("events::four_kinds_of_world_have_a_line_for_the_steward") {
  for (const Setting s : Setting_ALL) {
    std::optional<std::string_view> want;
    if (s == Setting::NoUnderwear) {
      want = NO_UNDERWEAR_LINE;
    } else if (s == Setting::NoOuterwear) {
      want = NO_OUTERWEAR_LINE;
    } else if (s == Setting::LeafClothes) {
      want = LEAF_CLOTHES_LINE;
    } else if (std::ranges::contains(NATURE_PLACES, s)) {
      want = NATURE_LINE;
    }
    REQUIRE(clothing_line(s) == want);
    std::vector<std::string_view> lines;
    if (want) {
      lines.push_back(*want);
    }
    REQUIRE(Worlds(s).clothing_lines() == lines);
  }
}

// §5.3: several lines come in the card's order; a member without one adds nothing; the nature line
// is there once (§4.3).
TEST_CASE("events::the_lines_of_several_worlds_come_in_the_cards_order") {
  using enum Setting;
  using Case = std::pair<std::vector<Setting>, std::vector<std::string_view>>;
  const std::vector<Case> cases{
      {{NoUnderwear, LeafClothes}, {NO_UNDERWEAR_LINE, LEAF_CLOTHES_LINE}},
      {{LeafClothes, NoUnderwear}, {LEAF_CLOTHES_LINE, NO_UNDERWEAR_LINE}},
      {{Seaside, NoOuterwear}, {NATURE_LINE, NO_OUTERWEAR_LINE}},
      {{NoOuterwear, Fantasy, Seaside}, {NO_OUTERWEAR_LINE, NATURE_LINE}},
      {{Modern, NoUnderwear, Dream}, {NO_UNDERWEAR_LINE}},
      {{Nature, NoUnderwear, Steppe, Frozen}, {NATURE_LINE, NO_UNDERWEAR_LINE}},
      {{Modern, Fantasy, Artists}, {}},
  };
  for (const auto& [worlds, want] : cases) {
    REQUIRE(Worlds::of(worlds).clothing_lines() == want);
  }
}

// §5.3, row for row: the styles each clothing rule leaves; every other world leaves them all; of
// several worlds, those every rule leaves.
TEST_CASE("events::a_clothing_rule_leaves_some_styles") {
  using enum WearStyle;
  std::vector<WearStyle> but_underwear;
  for (const WearStyle s : WearStyle_ALL) {
    if (s != Underwear && s != Lingerie) {
      but_underwear.push_back(s);
    }
  }
  REQUIRE(but_underwear.size() == WearStyle_ALL.size() - 2);
  const std::vector<WearStyle> without_outerwear{
      Underwear, Lingerie, SexyPajamas, Swimsuit, Bathrobe, Towel,
  };
  const std::vector<WearStyle> leaves{Leaves, Leaf};
  const auto left = [](const Worlds& worlds) {
    std::vector<WearStyle> styles;
    for (const WearStyle s : WearStyle_ALL) {
      if (worlds.wears(s)) {
        styles.push_back(s);
      }
    }
    return styles;
  };
  const auto sorted = [](const std::vector<WearStyle>& styles) {
    std::vector<WearStyle> in_order;
    for (const WearStyle s : WearStyle_ALL) {
      if (std::ranges::contains(styles, s)) {
        in_order.push_back(s);
      }
    }
    return in_order;
  };
  for (const Setting s : Setting_ALL) {
    std::vector<WearStyle> want(WearStyle_ALL.begin(), WearStyle_ALL.end());
    if (s == Setting::NoUnderwear) {
      want = sorted(but_underwear);
    } else if (s == Setting::NoOuterwear) {
      want = sorted(without_outerwear);
    } else if (s == Setting::LeafClothes) {
      want = sorted(leaves);
    }
    REQUIRE(left(Worlds(s)) == want);
    for (const WearStyle style : WearStyle_ALL) {
      REQUIRE(wears(s, style) == std::ranges::contains(want, style));
    }
    // Over a place, and beside a nature place, the rule holds as it does alone.
    for (const Worlds& worlds :
         {worlds_of({Setting::Fantasy, s}), worlds_of({s, Setting::Seaside})}) {
      REQUIRE(left(worlds) == want);
    }
  }
  // `custom` stays in `no_underwear` alone.
  REQUIRE(wears(Setting::NoUnderwear, Custom));
  REQUIRE(!wears(Setting::NoOuterwear, Custom));
  REQUIRE(!wears(Setting::LeafClothes, Custom));
  // Per pair, in either order.
  const auto pairs = std::to_array<std::tuple<Setting, Setting, std::vector<WearStyle>>>({
      {Setting::NoUnderwear, Setting::NoOuterwear, {SexyPajamas, Swimsuit, Bathrobe, Towel}},
      {Setting::NoUnderwear, Setting::LeafClothes, {Leaves, Leaf}},
      {Setting::NoOuterwear, Setting::LeafClothes, {}},
  });
  for (const auto& [a, b, want] : pairs) {
    for (const Worlds& worlds : {worlds_of({a, b}), worlds_of({b, a})}) {
      REQUIRE(left(worlds) == sorted(want));
    }
  }
  REQUIRE(left(worlds_of({Setting::NoUnderwear, Setting::NoOuterwear, Setting::LeafClothes})) ==
          std::vector<WearStyle>{});
}

// §4.3: a place of the nature class among her worlds, alone or in a composite in either order, and
// never a premise or a place of another class.
TEST_CASE("events::a_nature_place_among_her_worlds_is_enough") {
  for (const Setting s : Setting_ALL) {
    const bool nature = std::ranges::contains(NATURE_PLACES, s);
    REQUIRE((class_(s) == WorldClass::Nature) == nature);
    REQUIRE(Worlds(s).lives_off_the_land() == nature);
    for (const Worlds& worlds : {
             worlds_of({Setting::Modern, s}),
             worlds_of({s, Setting::Fantasy, Setting::Artists}),
         }) {
      REQUIRE(worlds.lives_off_the_land() == nature);
    }
    for (const Worlds& worlds : {
             worlds_of({Setting::Seaside, s}),
             worlds_of({s, Setting::Dream, Setting::Frozen}),
         }) {
      REQUIRE(worlds.lives_off_the_land());
    }
  }
}

// §5.1: `fighting_together` never fits with `atlantis` among her worlds, alone or over a place that
// has it, `dream` included; no other kind is touched, and a world without firearms takes no kind.
TEST_CASE("events::the_fight_never_fits_with_atlantis_among_her_worlds") {
  const EventKind fight = FightingTogether;
  REQUIRE(!fits(fight, Setting::Atlantis));
  for (const Setting has_it : {
           Setting::Fantasy,
           Setting::WartimeSpy,
           Setting::Cyberpunk,
           Setting::WildWest,
           Setting::Dream,
       }) {
    REQUIRE(fits(fight, has_it));
    for (const Worlds& worlds : {
             worlds_of({has_it, Setting::Atlantis}),
             worlds_of({Setting::Atlantis, has_it}),
             worlds_of({has_it, Setting::Dream, Setting::Drinkers, Setting::Atlantis}),
         }) {
      REQUIRE(!fits(fight, worlds));
      // Everything else either place has is still there.
      for (const EventKind k : every()) {
        if (k != fight && (fits(k, has_it) || fits(k, Setting::Atlantis))) {
          REQUIRE(fits(k, worlds));
        }
      }
    }
  }
  // The spar and the hunt beside her remain.
  for (const EventKind k : {SparringTogether, HuntingTogether}) {
    REQUIRE(fits(k, Setting::Atlantis));
  }
  // No firearms takes no kind: the fight fits as the place has it.
  for (const Setting place : {Setting::Modern, Setting::Fantasy, Setting::Space}) {
    for (const Worlds& worlds : {
             worlds_of({place, Setting::NoFirearms}),
             worlds_of({Setting::NoFirearms, place}),
         }) {
      for (const EventKind k : every()) {
        REQUIRE(fits(k, worlds) == fits(k, place));
      }
    }
  }
  for (const EventKind k : every()) {
    REQUIRE(fits(k, Setting::NoFirearms) == fits(k, Setting::Modern));
  }
}

// §5.2: in `drinkers` an absent `alcoholic` reads `true`, in `eros_first` an absent `sex_addict`;
// what the card writes stands, and every other world reads the card as it is. Any member's reading
// holds.
TEST_CASE("events::drinkers_and_eros_first_read_an_absent_key_as_true") {
  using Reading = std::optional<bool> (*)(Setting, std::optional<bool>);
  using Readings = std::optional<bool> (Worlds::*)(std::optional<bool>) const;
  const auto cases = std::to_array<std::tuple<Setting, Reading, Readings>>({
      {Setting::Drinkers, &alcoholic, &Worlds::alcoholic},
      {Setting::ErosFirst, &sex_addict, &Worlds::sex_addict},
  });
  for (const auto& [world, one, several] : cases) {
    REQUIRE(one(world, std::nullopt) == true);
    REQUIRE(one(world, true) == true);
    REQUIRE(one(world, false) == false);
    for (const Setting s : Setting_ALL) {
      if (s == world) {
        continue;
      }
      for (const std::optional<bool> card : CARDS) {
        REQUIRE(one(s, card) == card);
        REQUIRE((Worlds(s).*several)(card) == card);
      }
    }
    for (const Worlds& worlds : {
             Worlds(world),
             worlds_of({Setting::Modern, world}),
             worlds_of({world, Setting::Fantasy, Setting::Dream}),
         }) {
      REQUIRE((worlds.*several)(std::nullopt) == true);
      REQUIRE((worlds.*several)(true) == true);
      REQUIRE((worlds.*several)(false) == false);
    }
    const Worlds without = worlds_of({Setting::Modern, Setting::Fantasy, Setting::PoliceState});
    for (const std::optional<bool> card : CARDS) {
      REQUIRE((without.*several)(card) == card);
    }
  }
  // Each world reads its own key and not the other's.
  REQUIRE(sex_addict(Setting::Drinkers, std::nullopt) == std::nullopt);
  REQUIRE(alcoholic(Setting::ErosFirst, std::nullopt) == std::nullopt);
  const Worlds both = worlds_of({Setting::Drinkers, Setting::ErosFirst});
  REQUIRE(both.alcoholic(std::nullopt) == true);
  REQUIRE(both.sex_addict(std::nullopt) == true);
  REQUIRE(both.hygienic(std::nullopt) == std::nullopt);
  REQUIRE(!both.loves_money(std::nullopt));
}

// Spec 2026-12-13-five-accessories-shoes-six-card-keys-two-worlds-windsurf-five-life-events-served-
// model-and-card-v1-7-3-design.md §6: each of the four keys the draw reads weighs its kinds three
// times for `love` and a third for `dislike`, and no other kind.
TEST_CASE("events::the_v1_7_3_keys_weigh_their_kinds") {
  using Set = PersonaTraits (*)(Taste);
  const auto keys = std::to_array<std::pair<Set, std::vector<EventKind>>>({
      {
          [](Taste t) { return PersonaTraits{.sea_activities = t}; },
          {WantToSeeSea, OnABoat, OnACruise},
      },
      {[](Taste t) { return PersonaTraits{.water = t}; }, {WantToPlayWater, WantToSwim}},
      {[](Taste t) { return PersonaTraits{.tv = t}; }, {WatchingTv}},
      {[](Taste t) { return PersonaTraits{.radio = t}; }, {ListeningToRadio}},
  });
  const auto tastes = std::to_array<std::pair<Taste, double>>({
      {Taste::Love, PREFERENCE_FACTOR},
      {Taste::Dislike, 1.0 / PREFERENCE_FACTOR},
      {Taste::Neutral, 1.0},
  });
  for (const auto& [set, kinds] : keys) {
    for (const EventKind k : every()) {
      for (const auto& [t, on] : tastes) {
        const double want = std::ranges::contains(kinds, k) ? on : 1.0;
        REQUIRE(std::abs(trait_factor(k, set(t)) - want) < E);
      }
    }
  }
  // `jewelry` is the taste roll's alone.
  const PersonaTraits jeweller{.jewelry = Taste::Love};
  for (const EventKind k : every()) {
    REQUIRE(std::abs(trait_factor(k, jeweller) - 1.0) < E);
  }
}

// §9.2: the worlds of the three, world by world. A world has a kind when its class's base has it or
// the world adds it, unless the world removes it; `dream` has all three.
TEST_CASE("events::television_radio_and_newspapers_follow_the_world_table") {
  using S = Setting;
  using C = WorldClass;
  using Row =
      std::tuple<EventKind, std::vector<WorldClass>, std::vector<Setting>, std::vector<Setting>>;
  const auto table = std::to_array<Row>({
      {
          WatchingTv,
          {C::Modern, C::Cyber, C::Nature},
          {S::Space, S::DeepSpace, S::MechaWar, S::Atompunk},
          {
              S::IndustrialRevolution,
              S::WartimeSpy,
              S::Upheaval,
              S::Rebuilding,
              S::GreatDepression,
              S::WildWest,
              S::Frozen,
              S::DrownedWorld,
          },
      },
      {
          ListeningToRadio,
          {C::Modern, C::Cyber, C::Nature},
          {S::Space, S::DeepSpace, S::MechaWar, S::Atompunk, S::Wasteland},
          {S::IndustrialRevolution, S::WildWest, S::DrownedWorld},
      },
      {
          ReadingNewspaper,
          {C::Modern, C::Nature},
          {S::Steampunk, S::Atompunk},
          {S::Frozen, S::DrownedWorld},
      },
  });
  for (const auto& [kind, bases, adds, removes] : table) {
    REQUIRE(std::ranges::contains(WORLD_BOUND, kind));
    for (const Setting s : Setting_ALL) {
      const bool want =
          s == S::Dream ||
          ((std::ranges::contains(bases, class_(s)) || std::ranges::contains(adds, s)) &&
           !std::ranges::contains(removes, s));
      REQUIRE(fits(kind, s) == want);
      REQUIRE(fits(kind, worlds_of({s})) == want);
    }
  }
  REQUIRE(WORLD_BOUND.size() == 31);
  // Television is wherever video games are, and in `atompunk`.
  for (const Setting s : Setting_ALL) {
    REQUIRE(fits(WatchingTv, s) == (fits(Gaming, s) || s == S::Atompunk));
  }
  // A premise beside a place brings none of them.
  for (const EventKind k : {WatchingTv, ListeningToRadio, ReadingNewspaper}) {
    REQUIRE(fits(k, worlds_of({S::Technocracy})));
    REQUIRE(!fits(k, worlds_of({S::Shang, S::Technocracy})));
    REQUIRE(fits(k, worlds_of({S::Shang, S::Modern})));
  }
}

TEST_CASE("events::nothing_is_drawn_while_a_foreground_event_is_under_way") {
  const std::array h{past(TempWork, 1, 4)};
  REQUIRE(pick(h, EventKind_ALL, rolls(0.99, 0.5)) == std::nullopt);
  REQUIRE(pick(h, EventKind_ALL, rolls(0.0, 0.0)) == std::nullopt);
}

TEST_CASE("events::a_background_keeps_backgrounds_out_and_lets_incidents_in") {
  const std::array h{past(LongTrip, 24, 96)};
  for (int i = 0; i <= 20; ++i) {
    const double r = static_cast<double>(i) / 20.0;
    const EventKind k = unwrap(pick(h, EventKind_ALL, rolls(r, 0.5)));
    REQUIRE(!is_background(k));
  }
  REQUIRE(pick(h, std::array{Sick, BusinessTrip}, rolls(0.5, 0.5)) == std::nullopt);
}

TEST_CASE("events::hospital_and_surgery_rule_out_the_outdoor_incidents") {
  const auto outdoor = std::to_array<EventKind>({
      TempWork,
      PoliceEncounter,
      AnimalEncounter,
      HitStranger,
      HitSuperior,
      HitClient,
      GotHitByStranger,
      GotHitBySuperior,
      GotHitByClient,
      WantQuarrelStranger,
      ScoldedByStranger,
      WorkingOut,
      GotBumped,
  });
  for (const EventKind bg : {Hospitalized, PostSurgery}) {
    const std::array h{past(bg, 1, 72)};
    REQUIRE(pick(h, outdoor, rolls(0.0, 0.0)) == std::nullopt);
    REQUIRE(pick(h, std::array{Reading}, rolls(0.0, 0.0)) == Reading);
  }
  const auto allowed = std::to_array<EventKind>({
      Showering,
      Bathing,
      WantQuarrel,
      WantQuarrelSuperior,
      WantQuarrelClient,
      ScoldedBySuperior,
      ScoldedByClient,
  });
  for (const EventKind bg : {Hospitalized, PostSurgery}) {
    const std::array h{past(bg, 1, 72)};
    for (const EventKind k : allowed) {
      REQUIRE(pick(h, std::array{k}, rolls(0.0, 0.0)) == k);
    }
  }
  for (const EventKind bg : {Sick, Period, BusinessTrip, ShortTrip, LongTrip, HometownVisit}) {
    const std::array h{past(bg, 1, 48)};
    for (const EventKind k : outdoor) {
      REQUIRE(pick(h, std::array{k}, rolls(0.0, 0.0)) == k);
    }
  }
}

TEST_CASE("events::a_kind_is_eligible_again_exactly_one_cooldown_after_it_started") {
  const std::array only{Reading};
  PastEvent cooling_row = past(Reading, 12, 2);
  cooling_row.started_at = now() - Duration::hours(12) + Duration::seconds(1);
  const std::array cooling{cooling_row};
  REQUIRE(pick(cooling, only, rolls(0.0, 0.0)) == std::nullopt);
  const std::array ready{past(Reading, 12, 2)};
  REQUIRE(pick(ready, only, rolls(0.0, 0.0)) == Reading);
}

TEST_CASE("events::a_trip_starts_at_most_once_a_week_across_its_kinds") {
  const auto week = Duration::hours(std::int64_t{7} * 24);
  const auto trip = [](Timestamp started_at) {
    return PastEvent{
        .kind = BusinessTrip,
        .started_at = started_at,
        .ends_at = started_at + Duration::hours(24),
    };
  };
  const std::array only{ShortTrip};
  const std::array cooling{trip(now() - week + Duration::seconds(1))};
  REQUIRE(pick(cooling, only, rolls(0.0, 0.0)) == std::nullopt);
  const std::array ready{trip(now() - week)};
  REQUIRE(pick(ready, only, rolls(0.0, 0.0)) == ShortTrip);
}

TEST_CASE("events::a_body_state_starts_at_most_once_a_fortnight") {
  const auto fortnight = Duration::hours(std::int64_t{14} * 24);
  const auto sick = [](Timestamp started_at) {
    return PastEvent{
        .kind = Sick,
        .started_at = started_at,
        .ends_at = started_at + Duration::hours(24),
    };
  };
  const std::array only{Hospitalized};
  const std::array cooling{sick(now() - fortnight + Duration::seconds(1))};
  REQUIRE(pick(cooling, only, rolls(0.0, 0.0)) == std::nullopt);
  const std::array ready{sick(now() - fortnight)};
  REQUIRE(pick(ready, only, rolls(0.0, 0.0)) == Hospitalized);
}

TEST_CASE("events::the_gates") {
  const PersonaTraits none{};
  for (const EventKind k : {ExMessage, Breakup}) {
    REQUIRE(pick_with(none, std::nullopt, 1, {}, std::array{k}, rolls(0.0, 0.0)) == std::nullopt);
    REQUIRE(pick_with(none, std::nullopt, 2, {}, std::array{k}, rolls(0.0, 0.0)) == k);
  }
  const std::array desire{SuddenDesire};
  REQUIRE(pick_with(none, std::nullopt, 2, {}, desire, rolls(0.0, 0.0)) == std::nullopt);
  REQUIRE(pick_with(none, std::nullopt, 3, {}, desire, rolls(0.0, 0.0)) == SuddenDesire);
  const std::array period{Period};
  REQUIRE(pick_with(none, std::nullopt, 3, {}, period, rolls(0.0, 0.0)) == std::nullopt);
  REQUIRE(pick_with(female(), std::nullopt, 3, {}, period, rolls(0.0, 0.0)) == Period);
}

TEST_CASE("events::a_category_without_an_eligible_kind_takes_no_part") {
  // A category roll of 0 would land on `short` if it took part.
  REQUIRE(pick({}, std::array{Reading}, rolls(0.0, 0.0)) == Reading);
  const PersonaTraits none{};
  REQUIRE(pick_with(none, std::nullopt, 2, {}, std::array{SuddenDesire, Reading},
                    rolls(0.0, 0.0)) == Reading);
}

TEST_CASE("events::health_scales_the_body_category") {
  const std::array allowed{Reading, Sick};
  const auto with = [](Health health) { return PersonaTraits{.health = health}; };
  // mid 4 : body 0.5 (4.5) — 0.85 -> 3.825 < 4 -> mid; 0.92 -> 4.14 -> body.
  REQUIRE(pick_with(with(Health::Normal), std::nullopt, 3, {}, allowed, rolls(0.85, 0.0)) ==
          Reading);
  REQUIRE(pick_with(with(Health::Normal), std::nullopt, 3, {}, allowed, rolls(0.92, 0.0)) == Sick);
  // weak: body 1 (5) — 0.85 -> 4.25 -> body.
  REQUIRE(pick_with(with(Health::Weak), std::nullopt, 3, {}, allowed, rolls(0.85, 0.0)) == Sick);
  // strong: body 0.25 (4.25) — 0.92 -> 3.91 -> mid.
  REQUIRE(pick_with(with(Health::Strong), std::nullopt, 3, {}, allowed, rolls(0.92, 0.0)) ==
          Reading);
}

TEST_CASE("events::prefer_trip_scales_the_trip_category") {
  const std::array allowed{Reading, BusinessTrip};
  // mid 4 : trip 0.5 — 0.85 -> 3.825 -> mid; trip x3 = 1.5 (5.5) — 4.675 -> trip.
  REQUIRE(pick_with(PersonaTraits{}, std::nullopt, 3, {}, allowed, rolls(0.85, 0.0)) == Reading);
  const PersonaTraits traveller{.prefer_trip = true};
  REQUIRE(pick_with(traveller, std::nullopt, 3, {}, allowed, rolls(0.85, 0.0)) == BusinessTrip);
}

TEST_CASE("events::prefer_events_scales_mid_kinds_only") {
  const std::array allowed{Reading, Gaming};
  // reading 2 : gaming 2 — kind roll 0.4 -> 1.6 -> reading.
  REQUIRE(pick({}, allowed, rolls(0.0, 0.4)) == Reading);
  // gaming x3: 2 : 6 — 0.4 -> 3.2 >= 2 -> gaming.
  PersonaTraits gamer = female();
  gamer.prefer_events = {Gaming};
  REQUIRE(pick_with(gamer, std::nullopt, 3, {}, allowed, rolls(0.0, 0.4)) == Gaming);
  // A body kind in the list weighs nothing: sick 3 : period 3 — 0.6 -> period.
  PersonaTraits listed_sick = female();
  listed_sick.prefer_events = {Sick};
  REQUIRE(pick_with(listed_sick, std::nullopt, 3, {}, std::array{Sick, Period}, rolls(0.0, 0.6)) ==
          Period);
}

TEST_CASE("events::needs_scale_kinds_within_their_category") {
  constexpr NeedLevel High = NeedLevel::High;
  using Case = std::tuple<std::vector<EventKind>, std::optional<Needs>, double, EventKind>;
  const auto cases = std::to_array<Case>({
      // temp_work 3 : ex 1 — 0.6 -> 2.4 -> temp_work.
      {{ExMessage, TempWork}, std::nullopt, 0.6, TempWork},
      // emotional high: 3 : 3 — 0.6 -> 3.6 -> ex.
      {{ExMessage, TempWork}, needs(High), 0.6, ExMessage},
      // police 1 : animal 3 — 0.2 -> 0.8 -> police.
      {{PoliceEncounter, AnimalEncounter}, std::nullopt, 0.2, PoliceEncounter},
      // emotional high: 1 : 6 — 0.2 -> 1.4 -> animal.
      {{PoliceEncounter, AnimalEncounter}, needs(High), 0.2, AnimalEncounter},
      // unwell 1 : irritable 1 — 0.6 -> 1.2 -> irritable.
      {{Unwell, Irritable}, std::nullopt, 0.6, Irritable},
      // 1 : 1 — 0.4 -> 0.8 -> unwell.
      {{Unwell, Irritable}, std::nullopt, 0.4, Unwell},
      // emotional high: 1 : 2 — 0.4 -> 1.2 -> irritable.
      {{Unwell, Irritable}, needs(High), 0.4, Irritable},
      // temp_work 3 : reading 2 — 0.3 -> 1.5 -> temp_work.
      {{TempWork, Reading}, std::nullopt, 0.3, TempWork},
      // working_out 2 : reading 2 — 0.4 -> 1.6 -> working_out.
      {{WorkingOut, Reading}, std::nullopt, 0.4, WorkingOut},
      // sick 3 : hospitalized 0.5 — 0.9 -> 3.15 -> hospitalized.
      {{Sick, Hospitalized}, std::nullopt, 0.9, Hospitalized},
      // showering 2 : selfie 2 — 0.6 -> 2.4 -> selfie.
      {{Showering, TakingSelfie}, std::nullopt, 0.6, TakingSelfie},
      // police 1 : bathing 1 — 0.6 -> 1.2 -> bathing.
      {{PoliceEncounter, Bathing}, std::nullopt, 0.6, Bathing},
  });
  for (const auto& [allowed, n, roll, want] : cases) {
    REQUIRE(pick_with(female(), n, 3, {}, allowed, rolls(0.0, roll)) == want);
  }
}

// Every kind in `earlier()`, rung 3, a female persona, no needs: categories short 5, mid 4, body
// 0.5, trip 0.5 (10); within short police 1, animal 3, the three hits 1/6 each, desire 2,
// showering 2, bathing 1 (9.5); on_the_way needs a trip.
TEST_CASE("events::the_stages_pick_by_cumulative_weight") {
  const std::vector<EventKind> allowed = earlier();
  const auto at = [&allowed](double c, double k) { return unwrap(pick({}, allowed, rolls(c, k))); };
  REQUIRE(at(0.0, 0.0) == PoliceEncounter);
  REQUIRE(category(at(0.5 - E, 0.0)) == EventCategory::Short);
  REQUIRE(at(0.5 + E, 0.0) == TempWork);
  REQUIRE(category(at(0.9 - E, 0.0)) == EventCategory::Mid);
  REQUIRE(at(0.9 + E, 0.0) == Sick);
  REQUIRE(category(at(0.95 - E, 0.0)) == EventCategory::Body);
  REQUIRE(at(0.95 + E, 0.0) == BusinessTrip);
  REQUIRE(at(1.0, 1.0) == HometownVisit);
  const auto b = [](double w) { return w / 9.5; };
  REQUIRE(at(0.0, b(1.0) - E) == PoliceEncounter);
  REQUIRE(at(0.0, b(1.0) + E) == AnimalEncounter);
  REQUIRE(at(0.0, b(4.0) - E) == AnimalEncounter);
  REQUIRE(at(0.0, b(4.0) + E) == HitStranger);
  REQUIRE(at(0.0, b(4.0 + (1.0 / 6.0)) - E) == HitStranger);
  REQUIRE(at(0.0, b(4.0 + (1.0 / 6.0)) + E) == HitSuperior);
  REQUIRE(at(0.0, b(4.0 + (2.0 / 6.0)) - E) == HitSuperior);
  REQUIRE(at(0.0, b(4.0 + (2.0 / 6.0)) + E) == HitClient);
  REQUIRE(at(0.0, b(4.5) - E) == HitClient);
  REQUIRE(at(0.0, b(4.5) + E) == SuddenDesire);
  REQUIRE(at(0.0, b(6.5) - E) == SuddenDesire);
  REQUIRE(at(0.0, b(6.5) + E) == Showering);
  REQUIRE(at(0.0, b(8.5) + E) == Bathing);
  REQUIRE(at(0.0, 1.0) == Bathing);
}

TEST_CASE("events::fixed_and_ranged_durations") {
  const PersonaTraits persona = female();
  const auto lasts = [&persona](EventKind kind, double duration) {
    const std::array allowed{kind};
    return unwrap(draw(
                      DrawInput{
                          .now = now(),
                          .month = now().month(),
                          .needs = std::nullopt,
                          .intimacy_rung = 3,
                          .persona = &persona,
                          .history = {},
                          .allowed = allowed,
                          .ever_had_sex = false,
                          .romance_compatible = false,
                          .cycle = CycleRows(),
                      },
                      Rolls{.category = 0.0, .kind = 0.0, .duration = duration}))
        .lasts;
  };
  REQUIRE(lasts(PoliceEncounter, 0.0) == Duration::minutes(30));
  REQUIRE(lasts(PoliceEncounter, 0.99) == Duration::minutes(30));
  REQUIRE(lasts(TempWork, 0.7) == Duration::hours(4));
  REQUIRE(lasts(WorkingOut, 0.49) == Duration::hours(1));
  REQUIRE(lasts(WorkingOut, 0.5) == Duration::hours(2));
  REQUIRE(lasts(BusinessTrip, 0.5) == Duration::hours(24));
  REQUIRE(lasts(LongTrip, 0.0) == Duration::hours(72));
  REQUIRE(lasts(LongTrip, 1.0 - E) == Duration::hours(168));
  REQUIRE(lasts(LongTrip, 1.0) == Duration::hours(168));
  REQUIRE(lasts(Showering, 0.9) == Duration::minutes(30));
}

TEST_CASE("events::lookback_and_background_kinds") {
  REQUIRE(lookback() == Duration::hours(std::int64_t{90} * 24));
  REQUIRE(background_kinds() == std::vector<EventKind>{
                                    Sick,
                                    Period,
                                    Hospitalized,
                                    PostSurgery,
                                    BusinessTrip,
                                    ShortTrip,
                                    LongTrip,
                                    HometownVisit,
                                    TravelingTogether,
                                });
}

TEST_CASE("events::the_false_alarm_gates") {
  const PersonaTraits male{};
  const auto gates = std::to_array<std::pair<EventKind, std::uint8_t>>({
      {PeriodScare, 2},
      {PregnancyScare, 3},
  });
  for (const auto& [k, min_rung] : gates) {
    // A late-period scare is drawn only in the days before her period is due.
    const CycleRows cycle = k == PeriodScare ? cycle_of(due_tomorrow()) : CycleRows();
    const auto kind = [&cycle, k](const PersonaTraits& p, std::uint8_t rung) {
      return drawn_kind(draw_cycle(p, cycle, {}, std::array{k}, rung, rolls(0.0, 0.0)));
    };
    REQUIRE(kind(female(), static_cast<std::uint8_t>(min_rung - 1)) == std::nullopt);
    REQUIRE(kind(female(), min_rung) == k);
    REQUIRE(kind(male, 3) == std::nullopt);
  }
}

TEST_CASE("events::a_period_rules_the_false_alarms_out") {
  // The anchor row under way is her period: it is in the cycle rows and in the history, as the
  // server reads it.
  const PastEvent period = past(Period, 24, 96);
  const std::array h{period};
  const auto kind = [](const CycleRows& cycle, std::span<const PastEvent> history, EventKind k) {
    return drawn_kind(draw_cycle(female(), cycle, history, std::array{k}, 3, rolls(0.0, 0.0)));
  };
  for (const EventKind k : {PeriodScare, PregnancyScare}) {
    REQUIRE(kind(cycle_of(period), h, k) == std::nullopt);
  }
  // An incident is still drawn.
  REQUIRE(kind(cycle_of(period), h, Reading) == Reading);
  const std::array trip{past(BusinessTrip, 2, 24)};
  REQUIRE(kind(cycle_of(due_tomorrow()), trip, PeriodScare) == PeriodScare);
}

// Spec 2026-11-24-period-cycle-design.md §5.
TEST_CASE("events::period_is_drawn_once") {
  // No anchor: drawn, and it lasts by health.
  const auto by_health = std::to_array<std::pair<Health, int>>({
      {Health::Strong, 1},
      {Health::Normal, 3},
      {Health::Weak, 5},
  });
  for (const auto& [health, days] : by_health) {
    PersonaTraits persona = female();
    persona.health = health;
    const Drawn d =
        unwrap(draw_cycle(persona, CycleRows(), {}, std::array{Period}, 3, rolls(0.0, 0.0)));
    REQUIRE(d.kind == Period);
    REQUIRE(d.lasts == Duration::days(days));
  }
  // With an anchor, however old: never again.
  const CycleRows rows = cycle_of(anchor(400 * 24));
  REQUIRE(draw_cycle(female(), rows, {}, std::array{Period}, 3, rolls(0.0, 0.0)) == std::nullopt);
}

// Spec 2026-11-24-period-cycle-design.md §6.
TEST_CASE("events::a_scare_is_drawn_only_in_the_three_days_before_her_period") {
  const auto scare = [](const CycleRows& rows, const PersonaTraits& persona, std::uint8_t rung,
                        double duration) {
    return draw_cycle(persona, rows, {}, std::array{PeriodScare}, rung,
                      Rolls{.category = 0.0, .kind = 0.0, .duration = duration});
  };
  const CycleRows due = cycle_of(due_tomorrow());
  Drawn d = unwrap(scare(due, female(), 2, 0.0));
  REQUIRE(d.kind == PeriodScare);
  REQUIRE(d.lasts == Duration::hours(24 + 24));
  d = unwrap(scare(due, female(), 2, 0.99));
  REQUIRE(d.lasts == Duration::hours(24 + 72));
  // Mid-cycle.
  REQUIRE(scare(cycle_of(anchor(10 * 24)), female(), 2, 0.0) == std::nullopt);
  // No anchor.
  REQUIRE(scare(CycleRows(), female(), 2, 0.0) == std::nullopt);
  // The rung gate.
  REQUIRE(scare(due, female(), 1, 0.0) == std::nullopt);
  PersonaTraits no_trait = female();
  no_trait.period = false;
  REQUIRE(scare(due, no_trait, 2, 0.0) == std::nullopt);
  // The window opens exactly three days before the due moment.
  REQUIRE(scare(cycle_of(anchor(25 * 24)), female(), 2, 0.0).has_value());
  REQUIRE(scare(cycle_of(anchor((25 * 24) - 1)), female(), 2, 0.0) == std::nullopt);
}

TEST_CASE("events::sex_before_her_period_makes_a_scare_likelier") {
  // Short, in draw order: animal_encounter 3.0 then period_scare 0.5. A kind roll of 0.7 lands on
  // the animal (2.45 of 3.5) and, with the scare at 1.5, on the scare (3.15 of 4.5).
  const CycleRows rows = cycle_of(due_tomorrow());
  const std::array both{AnimalEncounter, PeriodScare};
  const auto kind = [&rows, &both](std::span<const PastEvent> h) {
    return drawn_kind(draw_cycle(female(), rows, h, both, 2, rolls(0.0, 0.7)));
  };
  REQUIRE(kind({}) == AnimalEncounter);
  REQUIRE(kind(std::array{past(JustHaveSex, 24, 1)}) == PeriodScare);
  REQUIRE(kind(std::array{past(HavingSexTogether, 24, 1)}) == PeriodScare);
  // Before the window.
  REQUIRE(kind(std::array{past(JustHaveSex, 5 * 24, 1)}) == AnimalEncounter);
  // Once, however many: the scare weighs 1.5, not 4.5, so it takes the roll from 3/4.5 on and not
  // from 3/7.5.
  const std::array twice{past(JustHaveSex, 24, 1), past(HavingSexTogether, 30, 1)};
  const auto at = [&rows, &both, &twice](double roll) {
    return drawn_kind(draw_cycle(female(), rows, twice, both, 2, rolls(0.0, roll)));
  };
  REQUIRE(at(0.5) == AnimalEncounter);
  REQUIRE(at(0.68) == PeriodScare);
}

// Spec 2026-11-24-period-cycle-design.md §7: a derived period does what a `period` row under way
// does.
TEST_CASE("events::a_derived_period_acts_as_a_period_background") {
  // The anchor row under way, and period 1 derived from an anchor that started 28 days ago; the
  // history holds the anchor row as the server reads it.
  const PastEvent row = anchor(24);
  const PastEvent derived = on_period();
  const auto cases = std::to_array<std::pair<CycleRows, std::array<PastEvent, 1>>>({
      {cycle_of(row), {row}},
      {cycle_of(derived), {derived}},
  });
  for (const auto& [rows, history] : cases) {
    const auto kind = [&rows, &history](EventKind k) {
      return drawn_kind(draw_cycle(female(), rows, history, std::array{k}, 3, rolls(0.0, 0.0)));
    };
    for (const EventKind k : {ShortTrip, Sick}) {
      REQUIRE(kind(k) == std::nullopt);
    }
    REQUIRE(kind(PregnancyScare) == std::nullopt);
    REQUIRE(kind(AnimalEncounter) == AnimalEncounter);
  }
  // No trait, no cycle.
  PersonaTraits no_trait = female();
  no_trait.period = false;
  for (const EventKind k : {ShortTrip, Sick, PregnancyScare}) {
    REQUIRE(drawn_kind(draw_cycle(no_trait, cycle_of(derived), {}, std::array{k}, 3,
                                  rolls(0.0, 0.0))) == k);
  }
}

TEST_CASE("events::irritable_follows_a_period_for_two_days_after") {
  // Mid, in draw order: reading 2 then irritable 1.
  const auto kind = [](const CycleRows& rows, std::span<const PastEvent> history, double roll) {
    return drawn_kind(
        draw_cycle(female(), rows, history, std::array{Reading, Irritable}, 3, rolls(0.0, roll)));
  };
  // Irritable weighs 3 with a live period: it takes the roll from 2/5.
  const auto weighs_three = [&kind](const CycleRows& rows, std::span<const PastEvent> history) {
    return kind(rows, history, 0.39) == Reading && kind(rows, history, 0.41) == Irritable;
  };
  // Irritable weighs 1 otherwise: it takes the roll from 2/3.
  const auto weighs_one = [&kind](const CycleRows& rows, std::span<const PastEvent> history) {
    return kind(rows, history, 0.65) == Reading && kind(rows, history, 0.68) == Irritable;
  };
  REQUIRE(weighs_one(CycleRows(), {}));
  // The anchor row under way, a derived period under way, and one that ended 24 hours ago.
  REQUIRE(weighs_three(cycle_of(anchor(24)), {}));
  REQUIRE(weighs_three(cycle_of(on_period()), {}));
  REQUIRE(weighs_three(cycle_of(anchor(32 * 24)), {}));
  // One that ended 72 hours ago.
  REQUIRE(weighs_one(cycle_of(anchor(34 * 24)), {}));
  // The anchor row, held in the history and in the cycle rows, is one prior and not two.
  REQUIRE(weighs_three(cycle_of(anchor(24)), std::array{anchor(24)}));
  // The multiplier itself: the latest period is one more prior.
  const std::optional<PastEvent> latest =
      latest_period(cycle_of(on_period()), Health::Normal, now());
  REQUIRE(follow_factor(Irritable, {}, latest ? &*latest : nullptr, now()) ==
          FOLLOW_FACTOR * follow_factor(Irritable, {}, nullptr, now()));
}

TEST_CASE("events::a_derived_period_does_not_cool_the_body_category") {
  // Period 1 started five days ago; the anchor row is 33 days old.
  const CycleRows rows = cycle_of(anchor(33 * 24));
  REQUIRE(drawn_kind(draw_cycle(female(), rows, {}, std::array{Sick}, 3, rolls(0.0, 0.0))) == Sick);
}

TEST_CASE("events::a_scare_under_way_stops_nothing") {
  const PastEvent s = past(PeriodScare, 24, 96);
  const CycleRows rows{.period = anchor((27 * 24) + 12), .scare = s};
  const std::array history{s};
  for (const EventKind k : {AnimalEncounter, ShortTrip}) {
    REQUIRE(drawn_kind(draw_cycle(female(), rows, history, std::array{k}, 3, rolls(0.0, 0.0))) ==
            k);
  }
  // One per cycle.
  REQUIRE(draw_cycle(female(), rows, history, std::array{PeriodScare}, 3, rolls(0.0, 0.0)) ==
          std::nullopt);
}

TEST_CASE("events::a_scare_waits_for_a_foreground_to_end") {
  const CycleRows rows = cycle_of(due_tomorrow());
  REQUIRE(draw_cycle(female(), rows, std::array{past(Reading, 1, 3)}, std::array{PeriodScare}, 2,
                     rolls(0.0, 0.0)) == std::nullopt);
}

TEST_CASE("events::hospital_and_surgery_rule_out_a_hard_battle") {
  for (const EventKind bg : {Hospitalized, PostSurgery}) {
    REQUIRE(pick(std::array{past(bg, 1, 72)}, std::array{InBattle}, rolls(0.0, 0.0)) ==
            std::nullopt);
    REQUIRE(pick(std::array{past(bg, 1, 72)}, std::array{Asleep}, rolls(0.0, 0.0)) == Asleep);
    REQUIRE(pick(std::array{past(bg, 1, 72)}, std::array{Busy}, rolls(0.0, 0.0)) == Busy);
  }
  REQUIRE(pick(std::array{past(Sick, 1, 48)}, std::array{InBattle}, rolls(0.0, 0.0)) == InBattle);
}

TEST_CASE("events::offline_kinds_share_a_twelve_hour_cooldown") {
  const auto asleep_at = [](std::int64_t hours_ago) {
    return PastEvent{
        .kind = Asleep,
        .started_at = now() - Duration::hours(hours_ago),
        .ends_at = now() - Duration::hours(hours_ago) + Duration::hours(1),
    };
  };
  const PastEvent cooling_row{
      .kind = Asleep,
      .started_at = now() - Duration::hours(12) + Duration::seconds(1),
      .ends_at = now() - Duration::hours(11),
  };
  const std::array cooling{cooling_row};
  for (const EventKind k : {Busy, InBattle, AwayFromPhone}) {
    REQUIRE(pick(cooling, std::array{k}, rolls(0.0, 0.0)) == std::nullopt);
    REQUIRE(pick(std::array{asleep_at(12)}, std::array{k}, rolls(0.0, 0.0)) == k);
  }
  REQUIRE(pick(cooling, std::array{Reading}, rolls(0.0, 0.0)) == Reading);
}

TEST_CASE("events::offline_false_alarm_and_told") {
  const PersonaTraits none{};
  for (const EventKind k : EventKind_ALL) {
    // `out_shopping` is the one kind whose answer follows the persona.
    REQUIRE(is_offline(k, none) == (k == AwayFromPhone || k == Busy || k == InBattle ||
                                    k == Asleep || k == BrosGathering || k == SisGathering ||
                                    k == HavingSex));
    REQUIRE(is_false_alarm(k) == (k == PeriodScare || k == PregnancyScare));
  }
  REQUIRE(!is_told(Busy, 1, none));
  REQUIRE(is_told(Busy, 2, none));
  REQUIRE(!is_told(InBattle, 1, none));
  REQUIRE(is_told(InBattle, 3, none));
  REQUIRE(!is_told(Asleep, 3, none));
  REQUIRE(!is_told(AwayFromPhone, 3, none));
  REQUIRE(is_told(Reading, 1, none));
  REQUIRE(is_told(PeriodScare, 2, none));
  for (const EventKind k : chain(conflict(), std::array{GotBumped})) {
    REQUIRE(is_told(k, 0, none));
  }
}

TEST_CASE("events::the_added_kinds_last") {
  const PersonaTraits persona = female();
  const CycleRows cycle = cycle_of(due_tomorrow());
  const auto lasts = [&persona, &cycle](EventKind kind, double duration) {
    const std::array allowed{kind};
    return unwrap(draw(
                      DrawInput{
                          .now = now(),
                          .month = now().month(),
                          .needs = std::nullopt,
                          .intimacy_rung = 3,
                          .persona = &persona,
                          .history = {},
                          .allowed = allowed,
                          .ever_had_sex = false,
                          .romance_compatible = false,
                          .cycle = cycle,
                      },
                      Rolls{.category = 0.0, .kind = 0.0, .duration = duration}))
        .lasts;
  };
  // Due in 24 hours; a duration of 0.5 ends it two days after that.
  REQUIRE(lasts(PeriodScare, 0.5) == Duration::hours(24 + 48));
  REQUIRE(lasts(PregnancyScare, 0.9) == Duration::hours(1));
  REQUIRE(lasts(Busy, 0.0) == Duration::hours(1));
  REQUIRE(lasts(Busy, 1.0) == Duration::hours(3));
  REQUIRE(lasts(InBattle, 0.0) == Duration::hours(2));
  REQUIRE(lasts(InBattle, 1.0) == Duration::hours(4));
  REQUIRE(lasts(Asleep, 0.0) == Duration::hours(1));
  REQUIRE(lasts(Asleep, 1.0) == Duration::hours(4));
  std::vector<std::pair<EventKind, Duration>> cases{{GotBumped, Duration::minutes(30)}};
  for (const EventKind k : chain(WANT_QUARREL, SCOLDED_BY, HIT)) {
    cases.emplace_back(k, Duration::hours(1));
  }
  for (const EventKind k : GOT_HIT_BY) {
    cases.emplace_back(k, Duration::hours(4));
  }
  for (const auto& [k, want] : cases) {
    REQUIRE(lasts(k, 0.0) == want);
    REQUIRE(lasts(k, 1.0) == want);
  }
}

TEST_CASE("events::the_run_ins_have_no_gate") {
  const PersonaTraits none{};
  for (const EventKind k : chain(conflict(), std::array{GotBumped})) {
    REQUIRE(pick_with(none, std::nullopt, 0, {}, std::array{k}, rolls(0.0, 0.0)) == k);
  }
}

TEST_CASE("events::a_quarrel_weighs_double_when_she_needs_to_be_cared_for") {
  // police 1 : quarrel 0.25 — 0.75 x 1.25 = 0.94 lands on police; with emotional high, the quarrel
  // weighs 0.5: 0.75 x 1.5 = 1.125 lands on the quarrel.
  const Rolls r = rolls(0.0, 0.75);
  for (const EventKind k : WANT_QUARREL) {
    const auto at = [k, &r](std::optional<Needs> n) {
      return pick_with(female(), n, 3, {}, std::array{PoliceEncounter, k}, r);
    };
    REQUIRE(at(std::nullopt) == PoliceEncounter);
    REQUIRE(at(needs(NeedLevel::High)) == k);
  }
}

TEST_CASE("events::special_kinds_parse_but_are_never_drawn") {
  REQUIRE(EventKind_parse("taking_space") == TakingSpace);
  REQUIRE(EventKind_parse("fell_out") == FellOut);
  REQUIRE(!std::ranges::contains(EventKind_ALL, TakingSpace));
  REQUIRE(!std::ranges::contains(EventKind_ALL, FellOut));
  REQUIRE(EventKind_ALL.size() == 92);
  REQUIRE(EventKind_SPECIAL.size() == 69);
  for (const EventKind k : EventKind_SPECIAL) {
    REQUIRE(to_value(k).get<std::string>() == as_str(k));
    REQUIRE(EventKind_parse(as_str(k)) == k);
    for (int i = 0; i <= 10; ++i) {
      const double r = static_cast<double>(i) / 10.0;
      REQUIRE(pick({}, EventKind_SPECIAL, rolls(r, r)) == std::nullopt);
      REQUIRE(pick({}, EventKind_ALL, rolls(r, r)) != k);
    }
  }
}

TEST_CASE("events::taking_space_is_offline_fell_out_is_not") {
  const std::array personas{
      PersonaTraits(),
      female(),
      PersonaTraits{.prefer_trip = true},
  };
  for (const PersonaTraits& p : personas) {
    REQUIRE(is_offline(TakingSpace, p));
    REQUIRE(!is_offline(FellOut, p));
    for (std::uint8_t rung = 0; rung <= 4; ++rung) {
      REQUIRE(!is_told(TakingSpace, rung, p));
      REQUIRE(!is_told(FellOut, rung, p));
    }
  }
  REQUIRE(may_be_offline(TakingSpace));
  REQUIRE(!may_be_offline(FellOut));
}

TEST_CASE("events::a_separation_blocks_the_draw") {
  REQUIRE(category(TakingSpace) == EventCategory::Mid);
  REQUIRE(!is_background(TakingSpace));
  const std::array h{past(TakingSpace, 1, 24)};
  REQUIRE(pick(h, EventKind_ALL, rolls(0.99, 0.5)) == std::nullopt);
  REQUIRE(pick(h, EventKind_ALL, rolls(0.0, 0.0)) == std::nullopt);
}

TEST_CASE("events::shopping_finds_need_a_female_persona") {
  const PersonaTraits male{};
  const PersonaTraits she = female();
  for (std::uint8_t rung = 1; rung <= 3; ++rung) {
    for (const EventKind k : {SawBag, SawClothes}) {
      REQUIRE(pick_with(male, std::nullopt, rung, {}, std::array{k}, rolls(0.0, 0.0)) ==
              std::nullopt);
      REQUIRE(pick_with(she, std::nullopt, rung, {}, std::array{k}, rolls(0.0, 0.0)) == k);
    }
    for (const EventKind k : {OutShopping, BrosGathering, SisGathering}) {
      for (const PersonaTraits* persona : {&male, &she}) {
        REQUIRE(pick_with(*persona, std::nullopt, rung, {}, std::array{k}, rolls(0.0, 0.0)) == k);
      }
    }
  }
}

TEST_CASE("events::the_new_kinds_weigh_cool_and_last_as_specified") {
  // Short: police 1 : find 2 — 0.32 x 3 = 0.96 lands on police, 0.34 on the find.
  for (const EventKind k : {SawBag, SawClothes}) {
    REQUIRE(pick({}, std::array{PoliceEncounter, k}, rolls(0.0, 0.32)) == PoliceEncounter);
    REQUIRE(pick({}, std::array{PoliceEncounter, k}, rolls(0.0, 0.34)) == k);
  }
  // Mid: out_shopping 2 : gathering 1 — 0.66 x 3 = 1.98 lands on out_shopping, 0.68 on the
  // gathering.
  for (const EventKind k : {BrosGathering, SisGathering}) {
    REQUIRE(pick({}, std::array{OutShopping, k}, rolls(0.0, 0.66)) == OutShopping);
    REQUIRE(pick({}, std::array{OutShopping, k}, rolls(0.0, 0.68)) == k);
  }
  const auto cooldowns = std::to_array<std::pair<EventKind, int>>({
      {SawBag, 48},
      {SawClothes, 48},
      {OutShopping, 24},
      {BrosGathering, 72},
      {SisGathering, 72},
  });
  for (const auto& [k, cooldown] : cooldowns) {
    PastEvent cooling_row = past(k, cooldown, 1);
    cooling_row.started_at = now() - Duration::hours(cooldown) + Duration::seconds(1);
    const std::array cooling{cooling_row};
    REQUIRE(pick(cooling, std::array{k}, rolls(0.0, 0.0)) == std::nullopt);
    REQUIRE(pick(std::array{past(k, cooldown, 1)}, std::array{k}, rolls(0.0, 0.0)) == k);
  }
  const PersonaTraits persona = female();
  const auto lasts = [&persona](EventKind kind, double duration) {
    const std::array allowed{kind};
    return unwrap(draw(
                      DrawInput{
                          .now = now(),
                          .month = now().month(),
                          .needs = std::nullopt,
                          .intimacy_rung = 3,
                          .persona = &persona,
                          .history = {},
                          .allowed = allowed,
                          .ever_had_sex = false,
                          .romance_compatible = false,
                          .cycle = CycleRows(),
                      },
                      Rolls{.category = 0.0, .kind = 0.0, .duration = duration}))
        .lasts;
  };
  for (const EventKind k : {SawBag, SawClothes}) {
    REQUIRE(lasts(k, 0.0) == Duration::hours(1));
    REQUIRE(lasts(k, 1.0) == Duration::hours(1));
  }
  for (const EventKind k : {OutShopping, BrosGathering, SisGathering}) {
    REQUIRE(lasts(k, 0.0) == Duration::hours(2));
    REQUIRE(lasts(k, 1.0) == Duration::hours(4));
  }
}

TEST_CASE("events::offline_kinds_list_what_takes_this_persona_offline") {
  const PersonaTraits male{};
  const PersonaTraits she = female();
  const std::vector<EventKind> male_kinds = offline_kinds(male);
  const std::vector<EventKind> female_kinds = offline_kinds(she);
  for (const std::vector<EventKind>* persona : {&male_kinds, &female_kinds}) {
    for (const EventKind k :
         {AwayFromPhone, Busy, InBattle, Asleep, BrosGathering, SisGathering, TakingSpace}) {
      REQUIRE(std::ranges::contains(*persona, k));
    }
    REQUIRE(!std::ranges::contains(*persona, FellOut));
    REQUIRE(!std::ranges::contains(*persona, Reading));
  }
  REQUIRE(!std::ranges::contains(male_kinds, OutShopping));
  REQUIRE(std::ranges::contains(female_kinds, OutShopping));
  const std::array cases{
      std::pair{&male, &male_kinds},
      std::pair{&she, &female_kinds},
  };
  for (const auto& [traits, kinds] : cases) {
    for (const EventKind k : every()) {
      REQUIRE(std::ranges::contains(*kinds, k) == is_offline(k, *traits));
    }
  }
}

TEST_CASE("events::told_follows_offline_and_rung") {
  const PersonaTraits male{};
  const PersonaTraits she = female();
  REQUIRE(!is_told(OutShopping, 1, she));
  REQUIRE(is_told(OutShopping, 2, she));
  REQUIRE(is_told(OutShopping, 3, she));
  for (std::uint8_t rung = 0; rung <= 3; ++rung) {
    REQUIRE(is_told(OutShopping, rung, male));
    for (const PersonaTraits* persona : {&male, &she}) {
      REQUIRE(!is_told(BrosGathering, rung, *persona));
      REQUIRE(!is_told(SisGathering, rung, *persona));
      REQUIRE(is_told(SawBag, rung, *persona));
      REQUIRE(is_told(SawClothes, rung, *persona));
    }
  }
}

TEST_CASE("events::shopping_and_gatherings_stay_home_from_hospital") {
  const std::array five{SawBag, SawClothes, OutShopping, BrosGathering, SisGathering};
  for (const EventKind bg : {Hospitalized, PostSurgery}) {
    const std::array h{past(bg, 1, 72)};
    for (const EventKind k : five) {
      REQUIRE(pick(h, std::array{k}, rolls(0.0, 0.0)) == std::nullopt);
    }
  }
  const std::array h{past(Sick, 1, 48)};
  for (const EventKind k : five) {
    REQUIRE(pick(h, std::array{k}, rolls(0.0, 0.0)) == k);
  }
}

TEST_CASE("events::offline_cooldown_is_persona_aware") {
  const PersonaTraits male{};
  const auto shopping = [](int started_hours_ago) {
    return std::array{past(OutShopping, started_hours_ago, 2)};
  };
  for (const EventKind k : {Busy, InBattle, Asleep, AwayFromPhone, BrosGathering}) {
    // Her shopping went dark 5 h ago: another offline kind waits.
    REQUIRE(pick_with(female(), std::nullopt, 3, shopping(5), std::array{k}, rolls(0.0, 0.0)) ==
            std::nullopt);
    // The same history under a persona who kept replying blocks nothing.
    REQUIRE(pick_with(male, std::nullopt, 3, shopping(5), std::array{k}, rolls(0.0, 0.0)) == k);
    // And 12 h after it started it is over for her too.
    REQUIRE(pick_with(female(), std::nullopt, 3, shopping(12), std::array{k}, rolls(0.0, 0.0)) ==
            k);
  }
  // The other way round: an offline kind in the history holds back her shopping only when shopping
  // would take her offline.
  const std::array asleep{past(Asleep, 5, 2)};
  REQUIRE(pick_with(female(), std::nullopt, 3, asleep, std::array{OutShopping}, rolls(0.0, 0.0)) ==
          std::nullopt);
  REQUIRE(pick_with(male, std::nullopt, 3, asleep, std::array{OutShopping}, rolls(0.0, 0.0)) ==
          OutShopping);
}

TEST_CASE("events::having_sex_is_offline_for_everyone_and_never_told") {
  const PersonaTraits none{};
  REQUIRE(is_offline(HavingSex, none));
  REQUIRE(is_offline(HavingSex, female()));
  REQUIRE(!is_told(HavingSex, 3, none));
  for (const EventKind k : {AdmiringScenery, AdmiringArt, TakingSelfie, OnTheRoad, WatchingShow}) {
    REQUIRE(!is_offline(k, none));
    REQUIRE(!is_offline(k, female()));
    REQUIRE(is_told(k, 1, none));
  }
}

TEST_CASE("events::hospital_keeps_the_sights_and_shows_in_but_allows_a_selfie") {
  const std::array allowed{
      AdmiringScenery, AdmiringArt, WatchingShow, OnTheRoad, HavingSex, TakingSelfie,
  };
  for (const EventKind bg : {Hospitalized, PostSurgery}) {
    const std::array h{past(bg, 24, 72)};
    for (const double c : {0.0, 0.99}) {
      for (const double k : {0.0, 0.25, 0.5, 0.75, 0.99}) {
        const std::optional<EventKind> got = pick(h, allowed, rolls(c, k));
        REQUIRE(got == TakingSelfie);
      }
    }
  }
}

TEST_CASE("events::seven_more_rules") {
  const auto cases =
      std::to_array<std::tuple<EventKind, double, std::int64_t, std::int64_t, std::int64_t>>({
          {AdmiringScenery, 2.0, 24, 1, 1},
          {AdmiringArt, 1.0, 48, 1, 1},
          {OnTheRoad, 2.0, 24, 2, 4},
          {WatchingShow, 1.0, 72, 2, 3},
          {HavingSex, 1.0, 48, 1, 2},
      });
  for (const auto& [k, weight, cooldown, lo, hi] : cases) {
    const Rule r = rule(k);
    REQUIRE(std::abs(r.weight - weight) < E);
    REQUIRE(r.cooldown_hours == cooldown);
    REQUIRE(lasts(k, 0.0) == Duration::hours(lo));
    REQUIRE(lasts(k, 0.999) == Duration::hours(hi));
  }
  const Rule r = rule(TakingSelfie);
  REQUIRE(std::abs(r.weight - 2.0) < E);
  REQUIRE(r.cooldown_hours == 24);
  REQUIRE(lasts(TakingSelfie, 0.5) == Duration::minutes(30));
}

TEST_CASE("events::a_live_prior_triples_its_follow_on") {
  // HavingSex 1 : Reading 2. With ex_message live, HavingSex weighs 3: 0.5 x 5 = 2.5 lands on
  // HavingSex; without, 0.5 x 3 = 1.5 on Reading. `having_sex` is drawn for a sex addict only; the
  // factor leaves it be.
  const PersonaTraits none = addict(true);
  const std::array live{past(ExMessage, 20, 3)};
  const Rolls r = rolls(0.0, 0.5);
  REQUIRE(pick_with(none, std::nullopt, 3, live, std::array{HavingSex, Reading}, r) == HavingSex);
  REQUIRE(pick_with(none, std::nullopt, 3, {}, std::array{HavingSex, Reading}, r) == Reading);
}

TEST_CASE("events::a_prior_ended_49_hours_ago_is_not_live") {
  const PersonaTraits none{};
  const std::array stale{past(ExMessage, 52, 3)};
  REQUIRE(pick_with(none, std::nullopt, 3, stale, std::array{HavingSex, Reading},
                    rolls(0.0, 0.5)) == Reading);
}

TEST_CASE("events::a_background_under_way_is_live") {
  const PersonaTraits fantasy{.setting = Setting::Fantasy};
  const std::array trip{past(ShortTrip, 2, 48)};
  REQUIRE(pick_with(fantasy, std::nullopt, 3, trip, std::array{OnTheRoad, Reading},
                    rolls(0.0, 0.5)) == OnTheRoad);
}

TEST_CASE("events::two_live_priors_multiply") {
  // HavingSex 1 x 3 x 3 = 9 : Reading 2 — 0.8 x 11 = 8.8 lands on HavingSex. `having_sex` is drawn
  // for a sex addict only; the factor leaves it be.
  const PersonaTraits none = addict(true);
  const std::array live{past(ExMessage, 20, 3), past(SuddenDesire, 10, 1)};
  REQUIRE(pick_with(none, std::nullopt, 3, live, std::array{HavingSex, Reading}, rolls(0.0, 0.8)) ==
          HavingSex);
}

TEST_CASE("events::a_live_prior_never_lifts_a_gate") {
  const PersonaTraits male{};
  const std::array sick{past(Sick, 2, 72)};
  for (const double k : {0.0, 0.5, 0.99}) {
    REQUIRE(pick_with(male, std::nullopt, 3, sick, std::array{PeriodScare, Reading},
                      rolls(0.0, k)) == Reading);
  }
}

TEST_CASE("events::a_virgin_rarely_has_sex_until_she_has") {
  // Draw order is `ALL` order: Reading 2 then HavingSex 0.2 — 0.8 x 2.2 = 1.76 lands on Reading;
  // once she has, Reading 2 then HavingSex 1 — 0.8 x 3 = 2.4 lands on HavingSex. `having_sex` is
  // drawn for a sex addict only; the factor leaves it be.
  PersonaTraits virgin = addict(true);
  virgin.is_virgin = true;
  const std::array both{HavingSex, Reading};
  const Rolls r = rolls(0.0, 0.8);
  REQUIRE(pick_ever(virgin, false, both, r) == Reading);
  REQUIRE(pick_ever(virgin, true, both, r) == HavingSex);
  REQUIRE(pick_ever(addict(true), false, both, r) == HavingSex);
}

TEST_CASE("events::a_pregnancy_scare_is_unlikely_without_sex") {
  // AnimalEncounter 3 then PregnancyScare 0.5 x 0.2 = 0.1 — 0.9 x 3.1 = 2.79 lands on
  // AnimalEncounter; with a row, 3 then 0.5 — 0.9 x 3.5 = 3.15 on PregnancyScare.
  const std::array both{PregnancyScare, AnimalEncounter};
  const Rolls r = rolls(0.0, 0.9);
  REQUIRE(pick_ever(female(), false, both, r) == AnimalEncounter);
  REQUIRE(pick_ever(female(), true, both, r) == PregnancyScare);
}

TEST_CASE("events::homesick_steers_her_leave") {
  const std::array trips{HometownVisit, ShortTrip, BusinessTrip};
  const auto with = [](std::optional<bool> homesick) {
    return PersonaTraits{.homesick = homesick};
  };
  const auto at = [&trips](const PersonaTraits& p, double k) {
    return pick_ever(p, false, trips, rolls(0.0, k));
  };
  // Draw order is `ALL` order: BusinessTrip, ShortTrip, HometownVisit.
  // true: 3, 2/3, 3 (6 2/3) — spans [0, .45), [.45, .55), [.55, 1].
  const PersonaTraits home = with(true);
  REQUIRE(at(home, 0.44) == BusinessTrip);
  REQUIRE(at(home, 0.5) == ShortTrip);
  REQUIRE(at(home, 0.6) == HometownVisit);
  // false: 3, 2, 1/3 (5 1/3) — spans [0, .5625), [.5625, .9375), [.9375, 1].
  const PersonaTraits roams = with(false);
  REQUIRE(at(roams, 0.5) == BusinessTrip);
  REQUIRE(at(roams, 0.8) == ShortTrip);
  REQUIRE(at(roams, 0.95) == HometownVisit);
  // absent: 3, 2, 1 (6) — spans [0, .5), [.5, .833), [.833, 1].
  const PersonaTraits none = with(std::nullopt);
  REQUIRE(at(none, 0.4) == BusinessTrip);
  REQUIRE(at(none, 0.6) == ShortTrip);
  REQUIRE(at(none, 0.9) == HometownVisit);
}

TEST_CASE("events::sex_addict_scales_sudden_desire") {
  const std::array both{SuddenDesire, Showering};
  const auto with = [](std::optional<bool> sex_addict) {
    return PersonaTraits{.sex_addict = sex_addict};
  };
  const auto at = [&both](const PersonaTraits& p, double k) {
    return pick_ever(p, false, both, rolls(0.0, k));
  };
  // Draw order is `ALL` order: SuddenDesire, Showering.
  // true: 6, 2 (8) — spans [0, .75), [.75, 1].
  const PersonaTraits addict = with(true);
  REQUIRE(at(addict, 0.7) == SuddenDesire);
  REQUIRE(at(addict, 0.8) == Showering);
  // false: 2/3, 2 (8/3) — spans [0, .25), [.25, 1].
  const PersonaTraits not_addict = with(false);
  REQUIRE(at(not_addict, 0.2) == SuddenDesire);
  REQUIRE(at(not_addict, 0.3) == Showering);
  // absent: 2, 2 (4) — spans [0, .5), [.5, 1].
  const PersonaTraits none = with(std::nullopt);
  REQUIRE(at(none, 0.45) == SuddenDesire);
  REQUIRE(at(none, 0.55) == Showering);
  // The rung gate holds for an addict.
  REQUIRE(pick_with(addict, std::nullopt, 2, {}, std::array{SuddenDesire}, rolls(0.0, 0.0)) ==
          std::nullopt);
}

TEST_CASE("events::going_out_and_going_home_are_told_mid_kinds") {
  const auto cases = std::to_array<std::pair<EventKind, std::string_view>>({
      {WantToGoOut, "want_to_go_out"},
      {WantToGoHome, "want_to_go_home"},
  });
  for (const auto& [k, s] : cases) {
    REQUIRE(as_str(k) == s);
    REQUIRE(EventKind_parse(s) == k);
    REQUIRE(category(k) == EventCategory::Mid);
    const Rule r = rule(k);
    REQUIRE(r.weight == 1.0);
    REQUIRE(r.cooldown_hours == 24);
    REQUIRE(max_hours(r.lasts) == 3);
    REQUIRE(!may_be_offline(k));
    REQUIRE(is_told(k, 1, PersonaTraits{}));
    for (const EventKind bg : {Hospitalized, PostSurgery, Period, LongTrip}) {
      REQUIRE(pick(std::array{past(bg, 1, 72)}, std::array{k}, rolls(0.0, 0.0)) == k);
    }
  }
}

TEST_CASE("events::traveling_together_is_a_placed_background_she_does_not_tell") {
  const EventKind t = TravelingTogether;
  REQUIRE(
      (std::ranges::contains(EventKind_SPECIAL, t) && !std::ranges::contains(EventKind_ALL, t)));
  REQUIRE(EventKind_parse("traveling_together") == t);
  REQUIRE(category(t) == EventCategory::Trip);
  REQUIRE(!may_be_offline(t));
  for (std::uint8_t rung = 1; rung <= 3; ++rung) {
    REQUIRE(!is_told(t, rung, PersonaTraits{}));
  }
}

TEST_CASE("events::bathing_together_is_a_placed_incident_she_does_not_tell") {
  const EventKind b = BathingTogether;
  REQUIRE(
      (std::ranges::contains(EventKind_SPECIAL, b) && !std::ranges::contains(EventKind_ALL, b)));
  REQUIRE(EventKind_parse("bathing_together") == b);
  REQUIRE(category(b) == EventCategory::Short);
  REQUIRE(!may_be_offline(b));
  REQUIRE(fits(b, Setting::Fantasy));
  REQUIRE(lasts(b, 0.5) == Duration::minutes(30));
  for (std::uint8_t rung = 1; rung <= 5; ++rung) {
    REQUIRE(!is_told(b, rung, PersonaTraits{}));
  }
}

// Spec 2026-11-20-together-actions-state-in-picture-and-genome-routes-design.md §5.
TEST_CASE("events::the_together_kinds_are_placed_incidents_she_does_not_tell") {
  const auto cases = std::to_array<std::tuple<EventKind, std::string_view, Duration>>({
      {ShoweringTogether, "showering_together", Duration::minutes(30)},
      {SaunaTogether, "sauna_together", Duration::hours(1)},
      // Spec 2026-11-23-twelve-together-actions-and-propose-design.md §4.
      {UsingToiletTogether, "using_toilet_together", Duration::minutes(30)},
      {SmokingTogether, "smoking_together", Duration::minutes(30)},
      {HavingSexTogether, "having_sex_together", Duration::hours(1)},
      {WalkingTogether, "walking_together", Duration::hours(1)},
      {SmokingWeedTogether, "smoking_weed_together", Duration::minutes(30)},
      {JoggingTogether, "jogging_together", Duration::hours(1)},
      {YogaTogether, "yoga_together", Duration::hours(1)},
      {StargazingTogether, "stargazing_together", Duration::hours(1)},
      {HorseRidingTogether, "horse_riding_together", Duration::hours(1)},
      {StreakingTogether, "streaking_together", Duration::minutes(30)},
      {DrinkingTogether, "drinking_together", Duration::hours(1)},
  });
  for (const auto& [k, wire, length] : cases) {
    REQUIRE(
        (std::ranges::contains(EventKind_SPECIAL, k) && !std::ranges::contains(EventKind_ALL, k)));
    REQUIRE(as_str(k) == wire);
    REQUIRE(EventKind_parse(wire) == k);
    REQUIRE(to_value(k).get<std::string>() == wire);
    REQUIRE(category(k) == EventCategory::Short);
    REQUIRE(place(k) == Place::Neutral);
    REQUIRE((fits(k, Setting::Modern) && fits(k, Setting::Fantasy)));
    REQUIRE(!may_be_offline(k));
    REQUIRE(!is_offline(k, female()));
    const Rule r = rule(k);
    REQUIRE(r.weight == 0.0);
    REQUIRE(r.cooldown_hours == 0);
    for (const double roll : {0.0, 0.5, 0.99}) {
      REQUIRE(lasts(k, roll) == length);
    }
    for (std::uint8_t rung = 0; rung <= 5; ++rung) {
      REQUIRE(!is_told(k, rung, PersonaTraits{}));
    }
  }
}

// Spec 2026-11-23-hot-spring-fight-challenge-bet-design.md §5.
TEST_CASE("events::the_hot_spring_and_the_fight_are_placed_kinds") {
  const EventKind h = HotSpringTogether;
  REQUIRE(as_str(h) == "hot_spring_together");
  REQUIRE(category(h) == EventCategory::Short);
  REQUIRE(lasts(h, 0.0) == Duration::hours(1));
  REQUIRE(lasts(h, 0.99) == Duration::hours(1));
  REQUIRE((fits(h, Setting::Modern) && fits(h, Setting::Fantasy)));
  const EventKind f = FightingTogether;
  REQUIRE(as_str(f) == "fighting_together");
  REQUIRE(category(f) == EventCategory::Mid);
  REQUIRE(lasts(f, 0.0) == Duration::hours(1));
  REQUIRE(lasts(f, 0.999999) == Duration::hours(2));
  REQUIRE((fits(f, Setting::Fantasy) && !fits(f, Setting::Modern)));
  for (const EventKind k : {h, f}) {
    REQUIRE(
        (std::ranges::contains(EventKind_SPECIAL, k) && !std::ranges::contains(EventKind_ALL, k)));
    REQUIRE(EventKind_parse(as_str(k)) == k);
    const Rule r = rule(k);
    REQUIRE(r.weight == 0.0);
    REQUIRE(r.cooldown_hours == 0);
    REQUIRE(place(k) == Place::Neutral);
    REQUIRE((!may_be_offline(k) && !is_offline(k, female())));
    for (std::uint8_t rung = 0; rung <= 5; ++rung) {
      REQUIRE(!is_told(k, rung, PersonaTraits{}));
    }
  }
}

// Spec 2026-11-24-focused-tone-four-together-actions-and-user-gender-design.md §6.
TEST_CASE("events::the_four_new_together_kinds_are_placed_kinds") {
  const auto cases =
      std::to_array<std::tuple<EventKind, std::string_view, EventCategory, Duration, Duration>>({
          {
              WorkingOutTogether,
              "working_out_together",
              EventCategory::Short,
              Duration::hours(1),
              Duration::hours(1),
          },
          {
              SwimmingTogether,
              "swimming_together",
              EventCategory::Short,
              Duration::hours(1),
              Duration::hours(1),
          },
          {
              CyclingTogether,
              "cycling_together",
              EventCategory::Short,
              Duration::hours(1),
              Duration::hours(1),
          },
          {
              HikingTogether,
              "hiking_together",
              EventCategory::Mid,
              Duration::hours(2),
              Duration::hours(3),
          },
      });
  for (const auto& [k, wire, want_category, short_length, long_length] : cases) {
    REQUIRE(
        (std::ranges::contains(EventKind_SPECIAL, k) && !std::ranges::contains(EventKind_ALL, k)));
    REQUIRE(as_str(k) == wire);
    REQUIRE(EventKind_parse(wire) == k);
    REQUIRE(to_value(k).get<std::string>() == wire);
    REQUIRE(category(k) == want_category);
    REQUIRE(lasts(k, 0.0) == short_length);
    REQUIRE(lasts(k, 0.999999) == long_length);
    const Rule r = rule(k);
    REQUIRE(r.weight == 0.0);
    REQUIRE(r.cooldown_hours == 0);
    REQUIRE(place(k) == Place::Neutral);
    REQUIRE((!may_be_offline(k) && !is_offline(k, female())));
    REQUIRE(!speaks_emotionally(k));
    for (std::uint8_t rung = 0; rung <= 5; ++rung) {
      REQUIRE(!is_told(k, rung, PersonaTraits{}));
    }
    REQUIRE(fits(k, Setting::Modern));
    REQUIRE(fits(k, Setting::Fantasy) == (k != CyclingTogether));
  }
}

// Spec 2026-11-23-twelve-together-actions-and-propose-design.md §4: the one together kind that is
// `mid`, and she still answers during it.
TEST_CASE("events::asleep_together_is_a_mid_kind_of_one_to_four_hours") {
  const EventKind a = AsleepTogether;
  REQUIRE(
      (std::ranges::contains(EventKind_SPECIAL, a) && !std::ranges::contains(EventKind_ALL, a)));
  REQUIRE(as_str(a) == "asleep_together");
  REQUIRE(EventKind_parse("asleep_together") == a);
  REQUIRE(category(a) == EventCategory::Mid);
  REQUIRE(place(a) == Place::Neutral);
  REQUIRE((fits(a, Setting::Modern) && fits(a, Setting::Fantasy)));
  REQUIRE(!may_be_offline(a));
  REQUIRE(!is_offline(a, female()));
  const Rule r = rule(a);
  REQUIRE(r.weight == 0.0);
  REQUIRE(r.cooldown_hours == 0);
  REQUIRE(lasts(a, 0.0) == Duration::hours(1));
  REQUIRE(lasts(a, 0.999999) == Duration::hours(4));
  REQUIRE(lasts(a, 1.0) == Duration::hours(4));
  for (std::uint8_t rung = 0; rung <= 5; ++rung) {
    REQUIRE(!is_told(a, rung, PersonaTraits{}));
  }
}

TEST_CASE("events::on_a_date_is_a_placed_incident_she_does_not_tell") {
  const EventKind d = OnADate;
  REQUIRE(
      (std::ranges::contains(EventKind_SPECIAL, d) && !std::ranges::contains(EventKind_ALL, d)));
  REQUIRE(EventKind_parse("on_a_date") == OnADate);
  REQUIRE(as_str(d) == "on_a_date");
  REQUIRE(category(d) == EventCategory::Short);
  REQUIRE(!may_be_offline(d));
  REQUIRE(!is_offline(d, PersonaTraits{}));
  REQUIRE(!is_offline(d, female()));
  REQUIRE(place(d) == Place::Neutral);
  for (std::uint8_t rung = 1; rung <= 5; ++rung) {
    REQUIRE(!is_told(d, rung, PersonaTraits{}));
  }
}

TEST_CASE("events::a_trip_together_lasts_two_to_three_days") {
  REQUIRE(lasts(TravelingTogether, 0.0) == Duration::hours(48));
  REQUIRE(lasts(TravelingTogether, 1.0) == Duration::hours(72));
}

// She is with the user, so nothing may take her out of reach.
TEST_CASE("events::no_offline_kind_is_drawn_on_a_trip_together") {
  const PersonaTraits persona{};
  const auto at = [&persona](EventKind bg) {
    return pick_with(persona, std::nullopt, 3, std::array{past(bg, 1, 48)}, std::array{Asleep},
                     rolls(0.0, 0.0));
  };
  REQUIRE(at(ShortTrip) == Asleep); // alone on a trip she can sleep
  REQUIRE(at(TravelingTogether) == std::nullopt);
}

// Draw order is `ALL` order: Reading 2, WantToGoOut 1, WantToGoHome 1.
TEST_CASE("events::outing_steers_going_out_and_going_home") {
  constexpr NeedLevel High = NeedLevel::High;
  constexpr NeedLevel Low = NeedLevel::Low;
  constexpr NeedLevel Mid = NeedLevel::Mid;
  const std::array allowed{Reading, WantToGoOut, WantToGoHome};
  const auto at = [&allowed](std::optional<Needs> n, double k) {
    return pick_with(PersonaTraits(), n, 3, {}, allowed, rolls(0.0, k));
  };
  // 2 : 1 : 1 — 0.6 -> 2.4 -> out; 0.8 -> 3.2 -> home.
  REQUIRE(at(rated(Mid, Mid, Mid), 0.6) == WantToGoOut);
  REQUIRE(at(rated(Mid, Mid, Mid), 0.8) == WantToGoHome);
  // outing high: 2 : 3 : 1 — 0.8 -> 4.8 -> out.
  REQUIRE(at(rated(High, Mid, Mid), 0.8) == WantToGoOut);
  // outing low: 2 : 1 : 3 — 0.6 -> 3.6 -> home.
  REQUIRE(at(rated(Low, Mid, Mid), 0.6) == WantToGoHome);
}

TEST_CASE("events::the_urge_to_let_loose_sends_her_out_and_frays_her_temper") {
  constexpr NeedLevel High = NeedLevel::High;
  constexpr NeedLevel Mid = NeedLevel::Mid;
  const PersonaTraits none{};
  {
    // Reading 2 : WantToGoOut 1 — 0.55 -> 1.65 -> reading; indulgence high x2: 2 : 2 — 0.55 -> 2.2
    // -> out.
    const std::array out{Reading, WantToGoOut};
    const auto at = [&none, &out](std::optional<Needs> n, double k) {
      return pick_with(none, n, 3, {}, out, rolls(0.0, k));
    };
    REQUIRE(at(rated(Mid, Mid, Mid), 0.55) == Reading);
    REQUIRE(at(rated(Mid, High, Mid), 0.55) == WantToGoOut);
    // Outing too: 2 : 6 — 0.3 -> 2.4 -> out; outing alone 2 : 3 — 0.3 -> 1.5 -> reading.
    REQUIRE(at(rated(High, High, Mid), 0.3) == WantToGoOut);
    REQUIRE(at(rated(High, Mid, Mid), 0.3) == Reading);
  }
  // Irritable 1 : Busy 2 (ALL order) — 0.4 -> 1.2 -> busy; x2: 2 : 2 — 0.4 -> 1.6 -> irritable;
  // with emotional high x4: 4 : 2 — 0.6 -> 3.6 -> irritable; emotional alone 2 : 2 — 0.6 -> 2.4
  // -> busy.
  const std::array temper{Irritable, Busy};
  const auto at = [&none, &temper](std::optional<Needs> n, double k) {
    return pick_with(none, n, 3, {}, temper, rolls(0.0, k));
  };
  REQUIRE(at(rated(Mid, Mid, Mid), 0.4) == Busy);
  REQUIRE(at(rated(Mid, High, Mid), 0.4) == Irritable);
  REQUIRE(at(rated(Mid, High, High), 0.6) == Irritable);
  REQUIRE(at(rated(Mid, Mid, High), 0.6) == Busy);
}

// Spec 2026-12-12-worlds-into-premises-eight-premises-card-v1-7-2-and-event-cue-absence-design.md
// §5.5: `no_toilets` has no toilets, so `using_toilet` is never drawn there; every other world
// draws it. The kind is bound to no world.
TEST_CASE("events::only_no_toilets_has_no_toilets") {
  for (const Setting setting : Setting_ALL) {
    REQUIRE(has_toilets(setting) == (setting != Setting::NoToilets));
    const PersonaTraits p{.setting = setting};
    const std::optional<EventKind> want =
        setting != Setting::NoToilets ? std::optional<EventKind>{UsingToilet} : std::nullopt;
    for (std::uint8_t rung = 0; rung <= 3; ++rung) {
      REQUIRE(pick_with(p, std::nullopt, rung, {}, std::array{UsingToilet}, rolls(0.0, 0.0)) ==
              want);
    }
    REQUIRE(fits(UsingToilet, setting));
    REQUIRE(fits(UsingToiletTogether, setting));
  }
  // A persona without toilets still draws any other short kind.
  const PersonaTraits no_toilets{.setting = Setting::NoToilets};
  REQUIRE(pick_with(no_toilets, std::nullopt, 3, {}, std::array{Bathing}, rolls(0.0, 0.0)) ==
          Bathing);
}

// Spec 2026-12-13-five-accessories-shoes-six-card-keys-two-worlds-windsurf-five-life-events-served-
// model-and-card-v1-7-3-design.md §7: under the sea there is no weather and no sea to go and see,
// beside a place too; every other world draws them as before. `video_game` has the list `cyberpunk`
// has.
TEST_CASE("events::undersea_has_no_weather_and_video_game_reads_as_cyberpunk") {
  const auto draws = [](const Worlds& worlds, EventKind k) {
    const PersonaTraits p{.setting = worlds};
    // January, so that snow can fall.
    return draw_in_month(1, p, {}, std::array{k}, rolls(0.0, 0.0)) == k;
  };
  const std::array dry{Raining, Snowing, WantToSeeSea};
  const std::array all_worlds{
      worlds_of({Setting::Undersea}),
      worlds_of({Setting::Atlantis, Setting::Undersea}),
      worlds_of({Setting::Undersea, Setting::Fantasy, Setting::Drinkers}),
  };
  for (const Worlds& worlds : all_worlds) {
    for (const EventKind k : dry) {
      REQUIRE(!draws(worlds, k));
      for (std::uint8_t rung = 0; rung <= 4; ++rung) {
        const PersonaTraits p{.setting = worlds};
        REQUIRE(!passes_gate(k, rung, p, true));
        REQUIRE(!passes_gate(Thundering, rung, p, true));
      }
    }
    // Every other short kind is still drawn.
    REQUIRE(draws(worlds, Bathing));
    REQUIRE(draws(worlds, WantToSwim));
  }
  for (const Setting s : Setting_ALL) {
    if (s == Setting::Undersea) {
      continue;
    }
    for (const EventKind k : dry) {
      // It never snows where the rain never stops.
      const bool snowless = s == Setting::AlwaysRaining && k == Snowing;
      REQUIRE(draws(s, k) == !snowless);
    }
  }
  REQUIRE(is_premise(Setting::Undersea));
  REQUIRE(class_(Setting::Undersea) == WorldClass::Modern);
  REQUIRE(!is_premise(Setting::VideoGame));
  REQUIRE(class_(Setting::VideoGame) == WorldClass::Cyber);
  for (const EventKind k : every()) {
    REQUIRE(fits(k, Setting::VideoGame) == fits(k, Setting::Cyberpunk));
  }
}

// A kind her world lacks is never drawn, from the request's kinds or from her `prefer_events`.
TEST_CASE("events::a_kind_her_world_lacks_is_never_drawn") {
  using S = Setting;
  const auto cases = std::to_array<std::tuple<Setting, EventKind, EventKind>>({
      {S::Wasteland, OnABus, Driving},
      {S::Steampunk, Gaming, WatchingShow},
      {S::Digital, OutShopping, Gaming},
      {S::Cyberpunk, OnACarriage, OnATaxi},
      {S::MonsterTrainer, OnAPlane, OnTheRoad},
      {S::Ancient, Showering, OnACarriage},
      {S::Medieval, OutShopping, WatchingShow},
      {S::Renaissance, Gaming, AdmiringArt},
      {S::AgeOfDiscovery, OnATrain, OnTheRoad},
      {S::IndustrialRevolution, OnTheRoad, OnATrain},
      {S::Mmorpg, Driving, OutShopping},
      {S::Steppe, DiscoTogether, OnTheRoad},
      {S::AncientRome, PoliceEncounter, Showering},
      {S::Paleolithic, OnACarriage, OnTheRoad},
      {S::Shang, OutShopping, Showering},
      {S::CommunistUtopia, HouseViewingTogether, Gaming},
      {S::WartimeSpy, TakingSelfie, FightingTogether},
      {S::Unclothed, Strip, Reading},
      {S::Unclothed, SawClothes, OnABus},
      {S::Unclothed, Streaking, Gaming},
      {S::WizardSchool, Gaming, OnATrain},
      {S::Upheaval, TakingSelfie, OnACarriage},
      {S::Rebuilding, OnACarriage, OnATrain},
      {S::DrownedWorld, OnATrain, OnACruise},
      {S::Frozen, OnABus, Driving},
      {S::Outbreak, OnTheRoad, FightingTogether},
      {S::BodyCult, Gaming, Showering},
      {S::LastTrain, OnACruise, OnATrain},
      {S::BoomYears, TakingSelfie, Gaming},
      {S::ArabianNights, OnATrain, AdmiringArt},
  });
  for (const auto& [setting, lacks, has] : cases) {
    REQUIRE((!fits(lacks, setting) && fits(has, setting)));
    PersonaTraits p = female();
    p.setting = setting;
    p.prefer_events = {lacks};
    for (const double r : {0.0, 0.5, 0.99}) {
      REQUIRE(pick_with(p, std::nullopt, 3, {}, std::array{lacks}, rolls(0.0, r)) == std::nullopt);
    }
  }
}

// Spec 2026-12-09-card-v1-6-1-design.md §5.3.
TEST_CASE("events::a_gaming_taste_weighs_the_gaming_event_and_none_never_draws_it") {
  const auto with = [](std::optional<bool> gamer) { return PersonaTraits{.gamer = gamer}; };
  const double third = std::abs(trait_factor(Gaming, with(true)) - PREFERENCE_FACTOR);
  REQUIRE(third < 1e-9);
  REQUIRE(std::abs(trait_factor(Gaming, with(std::nullopt)) - 1.0) < 1e-9);
  REQUIRE(std::abs(trait_factor(Reading, with(true)) - 1.0) < 1e-9);
  const auto pick = [](const PersonaTraits& p, std::span<const EventKind> allowed, double kind) {
    return pick_with(p, std::nullopt, 3, {}, allowed, rolls(0.0, kind));
  };
  // `reading` 2 then `gaming` 2: 2 : 2 unset, 2 : 6 with a platform.
  const std::array both{Reading, Gaming};
  REQUIRE(pick(with(std::nullopt), both, 0.3) == Reading);
  REQUIRE(pick(with(true), both, 0.3) == Gaming);
  // `none`: never, from the request's kinds or from `prefer_events`.
  for (const double r : {0.0, 0.5, 0.99}) {
    REQUIRE(pick(with(false), std::array{Gaming}, r) == std::nullopt);
    REQUIRE(pick(with(false), both, r) == Reading);
    PersonaTraits prefers = with(false);
    prefers.prefer_events = {Gaming};
    REQUIRE(pick(prefers, std::array{Gaming}, r) == std::nullopt);
  }
}

// Spec 2026-11-26-more-together-actions-bath-outfit-chemistry-drop-and-custom-together-design.md
// §4.
TEST_CASE("events::the_six_new_together_kinds_are_placed_kinds") {
  const auto cases =
      std::to_array<std::tuple<EventKind, std::string_view, EventCategory, Duration, Duration>>({
          {
              DancingTogether,
              "dancing_together",
              EventCategory::Short,
              Duration::hours(1),
              Duration::hours(1),
          },
          {
              AdventuringTogether,
              "adventuring_together",
              EventCategory::Mid,
              Duration::hours(2),
              Duration::hours(3),
          },
          {
              PlayingWithFireTogether,
              "playing_with_fire_together",
              EventCategory::Short,
              Duration::hours(1),
              Duration::hours(1),
          },
          {
              SingingTogether,
              "singing_together",
              EventCategory::Short,
              Duration::hours(1),
              Duration::hours(1),
          },
          {
              SkinnyDippingTogether,
              "skinny_dipping_together",
              EventCategory::Short,
              Duration::hours(1),
              Duration::hours(1),
          },
          {
              CommittingCrimeTogether,
              "committing_crime_together",
              EventCategory::Short,
              Duration::hours(1),
              Duration::hours(1),
          },
      });
  for (const auto& [k, wire, want_category, short_length, long_length] : cases) {
    REQUIRE(
        (std::ranges::contains(EventKind_SPECIAL, k) && !std::ranges::contains(EventKind_ALL, k)));
    REQUIRE(as_str(k) == wire);
    REQUIRE(EventKind_parse(wire) == k);
    REQUIRE(to_value(k).get<std::string>() == wire);
    REQUIRE(category(k) == want_category);
    REQUIRE(lasts(k, 0.0) == short_length);
    REQUIRE(lasts(k, 0.999999) == long_length);
    const Rule r = rule(k);
    REQUIRE(r.weight == 0.0);
    REQUIRE(r.cooldown_hours == 0);
    REQUIRE(place(k) == Place::Neutral);
    REQUIRE(is_shared(k));
    REQUIRE((!may_be_offline(k) && !is_offline(k, female())));
    REQUIRE(!speaks_emotionally(k));
    for (std::uint8_t rung = 0; rung <= 5; ++rung) {
      REQUIRE(!is_told(k, rung, PersonaTraits{}));
    }
    REQUIRE((fits(k, Setting::Modern) && fits(k, Setting::Fantasy)));
  }
}

// Spec 2026-11-27-swim-outfit-ladder-and-fish-together-design.md §6.
TEST_CASE("events::fishing_and_naked_horse_riding_are_placed_kinds") {
  const auto cases =
      std::to_array<std::tuple<EventKind, std::string_view, EventCategory, Duration, Duration>>({
          {
              FishingTogether,
              "fishing_together",
              EventCategory::Mid,
              Duration::hours(2),
              Duration::hours(3),
          },
          {
              NakedHorseRidingTogether,
              "naked_horse_riding_together",
              EventCategory::Short,
              Duration::hours(1),
              Duration::hours(1),
          },
          // Spec 2026-11-27-together-action-groups-design.md §6.
          {
              NakedYogaTogether,
              "naked_yoga_together",
              EventCategory::Short,
              Duration::hours(1),
              Duration::hours(1),
          },
          {
              NakedHikingTogether,
              "naked_hiking_together",
              EventCategory::Mid,
              Duration::hours(2),
              Duration::hours(3),
          },
          {
              NakedHotSpringTogether,
              "naked_hot_spring_together",
              EventCategory::Short,
              Duration::hours(1),
              Duration::hours(1),
          },
      });
  for (const auto& [k, wire, want_category, short_length, long_length] : cases) {
    REQUIRE(
        (std::ranges::contains(EventKind_SPECIAL, k) && !std::ranges::contains(EventKind_ALL, k)));
    REQUIRE(as_str(k) == wire);
    REQUIRE(EventKind_parse(wire) == k);
    REQUIRE(to_value(k).get<std::string>() == wire);
    REQUIRE(category(k) == want_category);
    REQUIRE(lasts(k, 0.0) == short_length);
    REQUIRE(lasts(k, 0.999999) == long_length);
    const Rule r = rule(k);
    REQUIRE(r.weight == 0.0);
    REQUIRE(r.cooldown_hours == 0);
    REQUIRE(place(k) == Place::Neutral);
    REQUIRE(is_shared(k));
    REQUIRE((!may_be_offline(k) && !is_offline(k, female())));
    REQUIRE(!speaks_emotionally(k));
    for (std::uint8_t rung = 0; rung <= 5; ++rung) {
      REQUIRE(!is_told(k, rung, PersonaTraits{}));
    }
    REQUIRE((fits(k, Setting::Modern) && fits(k, Setting::Fantasy)));
  }
}

// Spec 2026-11-26-more-together-actions-bath-outfit-chemistry-drop-and-custom-together-design.md
// §8.2.
TEST_CASE("events::custom_together_is_a_placed_kind_in_neither_intimate_list") {
  const EventKind k = CustomTogether;
  REQUIRE(
      (std::ranges::contains(EventKind_SPECIAL, k) && !std::ranges::contains(EventKind_ALL, k)));
  REQUIRE(as_str(k) == "custom_together");
  REQUIRE(EventKind_parse("custom_together") == k);
  REQUIRE(to_value(k).get<std::string>() == "custom_together");
  REQUIRE(category(k) == EventCategory::Short);
  REQUIRE(lasts(k, 0.0) == Duration::hours(1));
  REQUIRE(lasts(k, 0.999999) == Duration::hours(1));
  const Rule r = rule(k);
  REQUIRE(r.weight == 0.0);
  REQUIRE(r.cooldown_hours == 0);
  REQUIRE(place(k) == Place::Neutral);
  REQUIRE(is_shared(k));
  REQUIRE((!may_be_offline(k) && !is_offline(k, female())));
  REQUIRE(!speaks_emotionally(k));
  for (std::uint8_t rung = 0; rung <= 5; ++rung) {
    REQUIRE(!is_told(k, rung, PersonaTraits{}));
  }
  REQUIRE((fits(k, Setting::Modern) && fits(k, Setting::Fantasy)));
  REQUIRE(!std::ranges::contains(EventKind_ENDS_ON_CHEMISTRY_DROP, k));
  REQUIRE(!std::ranges::contains(EventKind_HOLDS_BACK_INTIMATE_ASKS, k));
  REQUIRE(!std::ranges::contains(EventKind_SEX, k));
}

TEST_CASE("events::a_fantasy_persona_never_draws_a_modern_only_kind") {
  PersonaTraits fantasy = female();
  fantasy.setting = Setting::Fantasy;
  REQUIRE(pick_with(fantasy, std::nullopt, 3, {}, std::array{TakingSelfie}, rolls(0.5, 0.5)) ==
          std::nullopt);
  REQUIRE(pick_with(female(), std::nullopt, 3, {}, std::array{TakingSelfie}, rolls(0.5, 0.5)) ==
          TakingSelfie);
  PersonaTraits fan = fantasy;
  fan.prefer_events = {Gaming};
  for (const double r : {0.0, 0.5, 0.99}) {
    REQUIRE(pick_with(fan, std::nullopt, 3, {}, std::array{Gaming, Reading}, rolls(r, r)) ==
            Reading);
  }
  PersonaTraits worker = fan;
  worker.prefer_events = {TempWork};
  for (const double r : {0.0, 0.5, 0.99}) {
    REQUIRE(pick_with(worker, std::nullopt, 3, {}, std::array{TempWork, Reading}, rolls(r, r)) ==
            Reading);
  }
}

// Spec 2026-11-24-focused-tone-four-together-actions-and-user-gender-design.md §4.
TEST_CASE("events::five_modern_life_kinds_never_fit_fantasy") {
  PersonaTraits fantasy = female();
  fantasy.setting = Setting::Fantasy;
  for (const EventKind k : {SawBag, SawClothes, OutShopping, WantToQuitJob, AdmiringArt}) {
    REQUIRE((fits(k, Setting::Modern) && !fits(k, Setting::Fantasy)));
    PersonaTraits fan = fantasy;
    fan.prefer_events = {k};
    for (const double r : {0.0, 0.5, 0.99}) {
      REQUIRE(pick_with(fan, std::nullopt, 3, {}, std::array{k, Reading}, rolls(r, r)) == Reading);
    }
  }
}

TEST_CASE("events::a_strip_needs_closeness_and_a_compatible_pair") {
  REQUIRE(pick_romantic(3, std::array{Strip}, rolls(0.5, 0.5)) == Strip);
  REQUIRE(pick_romantic(2, std::array{Strip}, rolls(0.5, 0.5)) == std::nullopt);
  REQUIRE(pick_with(female(), std::nullopt, 3, {}, std::array{Strip}, rolls(0.5, 0.5)) ==
          std::nullopt);
}

TEST_CASE("events::the_eight_short_kinds") {
  const auto cases = std::to_array<std::tuple<EventKind, double, std::int64_t, Duration>>({
      {BirdEncounter, 2.0, 12, Duration::minutes(30)},
      {ExWantsBack, 0.5, 30 * DAY, Duration::hours(1)},
      {WantToQuitJob, 1.0, 7 * DAY, Duration::hours(1)},
      {PonderingLife, 2.0, 48, Duration::hours(1)},
      {Streaking, 0.5, 30 * DAY, Duration::minutes(30)},
      {WantToSeeSea, 2.0, 72, Duration::hours(1)},
      {WantHotSpring, 1.0, 72, Duration::hours(1)},
      {WantSauna, 1.0, 72, Duration::hours(1)},
  });
  for (const auto& [k, w, cd, want] : cases) {
    REQUIRE(category(k) == EventCategory::Short);
    REQUIRE(rule(k).weight == w);
    REQUIRE(rule(k).cooldown_hours == cd);
    REQUIRE(lasts(k, 0.5) == want);
    REQUIRE((!may_be_offline(k) && !is_photo(k)));
    REQUIRE(fits(k, Setting::Fantasy) == (k != WantToQuitJob));
    REQUIRE(is_told(k, 0, PersonaTraits{}));
    REQUIRE(std::ranges::contains(EventKind_ALL, k));
    REQUIRE(EventKind_parse(as_str(k)) == k);
  }
  REQUIRE(as_str(BirdEncounter) == "bird_encounter");
  REQUIRE(as_str(ExWantsBack) == "ex_wants_back");
  REQUIRE(as_str(WantToQuitJob) == "want_to_quit_job");
  REQUIRE(as_str(PonderingLife) == "pondering_life");
  REQUIRE(as_str(Streaking) == "streaking");
  REQUIRE(as_str(WantToSeeSea) == "want_to_see_sea");
  REQUIRE(as_str(WantHotSpring) == "want_hot_spring");
  REQUIRE(as_str(WantSauna) == "want_sauna");
}

TEST_CASE("events::the_eight_gates") {
  const PersonaTraits p;
  REQUIRE(!passes_gate(ExWantsBack, 1, p, false));
  REQUIRE(passes_gate(ExWantsBack, 2, p, false));
  REQUIRE(!passes_gate(Streaking, 3, p, false));
  REQUIRE(!passes_gate(Streaking, 2, p, true));
  REQUIRE(passes_gate(Streaking, 3, p, true));
  REQUIRE(passes_gate(PonderingLife, 0, p, false));
  // Not compatible at rung 3: never drawn.
  REQUIRE(pick_ever(p, false, std::array{Streaking}, rolls(0.0, 0.0)) == std::nullopt);
}

// An outdoor persona draws an outdoor kind she would not otherwise: the factor reaches the draw.
TEST_CASE("events::an_outdoor_persona_leans_outdoors") {
  const std::array only{Reading, WantToGoOut};
  const Rolls roll = rolls(0.0, 0.45);
  const auto at = [&only, roll](const PersonaTraits& p) {
    return pick_with(p, std::nullopt, 1, {}, only, roll);
  };
  REQUIRE(at(PersonaTraits{}) == Reading);
  const PersonaTraits out{.outdoorsy = Outdoorsy::Outdoor};
  REQUIRE(at(out) == WantToGoOut);
}

TEST_CASE("events::hygienic_scales_the_bathing_kinds") {
  for (const EventKind k : {Showering, Bathing, WantHotSpring, WantSauna}) {
    REQUIRE(hygienic_factor(k, with_hygienic(true)) == 3.0);
    REQUIRE(hygienic_factor(k, with_hygienic(false)) == 1.0 / 3.0);
    REQUIRE(hygienic_factor(k, with_hygienic(std::nullopt)) == 1.0);
  }
  REQUIRE(hygienic_factor(PonderingLife, with_hygienic(true)) == 1.0);
  // Draw order is `ALL` order: Showering, PonderingLife, both 2.
  const std::array both{Showering, PonderingLife};
  const auto at = [&both](const PersonaTraits& p, double k) {
    return pick_ever(p, false, both, rolls(0.0, k));
  };
  // true: 6, 2 — Showering below .75.
  REQUIRE(at(with_hygienic(true), 0.7) == Showering);
  REQUIRE(at(with_hygienic(true), 0.8) == PonderingLife);
  // false: 2/3, 2 — Showering below .25.
  REQUIRE(at(with_hygienic(false), 0.2) == Showering);
  REQUIRE(at(with_hygienic(false), 0.3) == PonderingLife);
  // unset: 2, 2 — Showering below .5.
  REQUIRE(at(with_hygienic(std::nullopt), 0.45) == Showering);
  REQUIRE(at(with_hygienic(std::nullopt), 0.55) == PonderingLife);
}

TEST_CASE("events::employed_scales_the_work_kinds") {
  for (const EventKind k : {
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
       }) {
    REQUIRE(employed_factor(k, with_employed(Employment::Free)) == 1.0 / 3.0);
    REQUIRE(employed_factor(k, with_employed(Employment::PartTime)) == 1.0);
    REQUIRE(employed_factor(k, with_employed(Employment::FullTime)) == 3.0);
  }
  for (const EventKind k : {
           Reading,
           WantQuarrel,
           WantQuarrelStranger,
           ScoldedByStranger,
           HitStranger,
           GotHitByStranger,
       }) {
    for (const Employment e : {Employment::Free, Employment::PartTime, Employment::FullTime}) {
      REQUIRE(employed_factor(k, with_employed(e)) == 1.0);
    }
  }
  // Draw order is `ALL` order: WantQuarrel (0.25), ScoldedBySuperior (1/3).
  const std::array both{WantQuarrel, ScoldedBySuperior};
  const auto at = [&both](const PersonaTraits& p, double k) {
    return pick_ever(p, false, both, rolls(0.0, k));
  };
  // full_time: 0.25, 1 — WantQuarrel below .2.
  const PersonaTraits full = with_employed(Employment::FullTime);
  REQUIRE(at(full, 0.15) == WantQuarrel);
  REQUIRE(at(full, 0.25) == ScoldedBySuperior);
  // free: 0.25, 1/9 — WantQuarrel below .69.
  const PersonaTraits free = with_employed(Employment::Free);
  REQUIRE(at(free, 0.65) == WantQuarrel);
  REQUIRE(at(free, 0.75) == ScoldedBySuperior);
}

TEST_CASE("events::moody_multiplies_with_employed_and_needs") {
  // police 1 : want_quarrel_superior 0.25 x employed 3 x needs 2 = 1.5 — 0.3 x 2.5 = 0.75 lands on
  // police; x moody 3 = 4.5 — 0.3 x 5.5 = 1.65 lands on want_quarrel_superior; 0.1 x 5.5 = 0.55
  // still lands on police, where moody applied twice (13.5) would not.
  const auto p = [](std::optional<bool> moody) {
    PersonaTraits traits = female();
    traits.moody = moody;
    traits.employed = Employment::FullTime;
    return traits;
  };
  const auto at = [](const PersonaTraits& persona, double roll) {
    return pick_with(persona, needs(NeedLevel::High), 3, {},
                     std::array{PoliceEncounter, WantQuarrelSuperior}, rolls(0.0, roll));
  };
  REQUIRE(at(p(std::nullopt), 0.3) == PoliceEncounter);
  REQUIRE(at(p(true), 0.3) == WantQuarrelSuperior);
  REQUIRE(at(p(true), 0.1) == PoliceEncounter);
}

TEST_CASE("events::a_free_persona_never_wants_to_quit") {
  const std::array only{WantToQuitJob};
  const auto at = [&only](Employment e) {
    return pick_ever(with_employed(e), false, only, rolls(0.0, 0.0));
  };
  REQUIRE(at(Employment::Free) == std::nullopt);
  REQUIRE(at(Employment::PartTime) == WantToQuitJob);
  REQUIRE(at(Employment::FullTime) == WantToQuitJob);
}

TEST_CASE("events::the_stock_lost_habit_and_sex_kinds") {
  const auto cases =
      std::to_array<std::tuple<EventKind, std::string_view, double, std::int64_t, Duration>>({
          {GotLost, "got_lost", 3.0, 48, Duration::hours(1)},
          {Drinking, "drinking", 2.0, 12, Duration::minutes(30)},
          {Smoking, "smoking", 2.0, 12, Duration::minutes(30)},
          {SmokingWeed, "smoking_weed", 2.0, 12, Duration::minutes(30)},
          {JustHaveSex, "just_have_sex", 1.0, 48, Duration::minutes(30)},
          {Masturbating, "masturbating", 1.0, 24, Duration::minutes(30)},
          {MissedRide, "missed_ride", 3.0, 48, Duration::hours(1)},
      });
  for (const auto& [k, wire, w, cd, want] : cases) {
    REQUIRE(as_str(k) == wire);
    REQUIRE(EventKind_parse(wire) == k);
    REQUIRE(std::ranges::contains(EventKind_ALL, k));
    REQUIRE(category(k) == EventCategory::Short);
    REQUIRE(rule(k).weight == w);
    REQUIRE(rule(k).cooldown_hours == cd);
    REQUIRE(lasts(k, 0.5) == want);
    REQUIRE((!may_be_offline(k) && !is_photo(k)));
    REQUIRE(is_told(k, 3, PersonaTraits{}));
    REQUIRE(fits(k, Setting::Fantasy));
  }
}

TEST_CASE("events::having_sex_and_masturbating_only_for_a_sex_addict") {
  for (const PersonaTraits& p : std::array{addict(std::nullopt), addict(false)}) {
    REQUIRE(!passes_gate(HavingSex, 5, p, true));
    REQUIRE(!passes_gate(Masturbating, 5, p, true));
    REQUIRE(pick_ever(p, true, std::array{HavingSex}, rolls(0.0, 0.0)) == std::nullopt);
  }
  const PersonaTraits yes = addict(true);
  REQUIRE(passes_gate(HavingSex, 0, yes, false));
  REQUIRE(passes_gate(Masturbating, 3, yes, false));
  REQUIRE(!passes_gate(Masturbating, 2, yes, false));
}

// Spec 2026-11-16-prune-life-events-design.md §4.2.
TEST_CASE("events::the_commute_kinds_come_up_only_on_a_trip") {
  const PersonaTraits modern;
  const PersonaTraits fantasy{.setting = Setting::Fantasy};
  const auto cases = std::to_array<std::pair<EventKind, const PersonaTraits*>>({
      {OnTheWay, &modern},
      {OnTheRoad, &fantasy},
  });
  for (const auto& [k, p] : cases) {
    const auto at = [&p, k](std::span<const PastEvent> history) {
      return pick_with(*p, std::nullopt, 1, history, std::array{k}, rolls(0.0, 0.0));
    };
    REQUIRE(at({}) == std::nullopt);
    for (const EventKind bg :
         {BusinessTrip, ShortTrip, LongTrip, HometownVisit, TravelingTogether}) {
      REQUIRE(at(std::array{past(bg, 1, 48)}) == k);
    }
    REQUIRE(at(std::array{past(Sick, 1, 48)}) == std::nullopt);
    // Ended an hour ago: inside the follow window, still not drawn.
    REQUIRE(at(std::array{past(BusinessTrip, 25, 24)}) == std::nullopt);
  }
}

TEST_CASE("events::she_gets_lost_only_on_a_trip") {
  const std::array only{GotLost};
  const PersonaTraits p;
  const auto at = [&p, &only](std::span<const PastEvent> history) {
    return pick_with(p, std::nullopt, 1, history, only, rolls(0.0, 0.0));
  };
  REQUIRE(at({}) == std::nullopt);
  for (const EventKind bg : {ShortTrip, LongTrip, HometownVisit, TravelingTogether}) {
    REQUIRE(at(std::array{past(bg, 1, 48)}) == GotLost);
  }
  for (const EventKind bg : {BusinessTrip, Sick}) {
    REQUIRE(at(std::array{past(bg, 1, 48)}) == std::nullopt);
  }
  REQUIRE(at(std::array{past(ShortTrip, 72, 48)}) == std::nullopt);
}

TEST_CASE("events::she_misses_a_ride_only_on_a_trip") {
  const std::array only{MissedRide};
  const PersonaTraits p;
  const auto at = [&p, &only](std::span<const PastEvent> history) {
    return pick_with(p, std::nullopt, 1, history, only, rolls(0.0, 0.0));
  };
  REQUIRE(at({}) == std::nullopt);
  for (const EventKind bg : {BusinessTrip, ShortTrip, LongTrip, HometownVisit, TravelingTogether}) {
    REQUIRE(at(std::array{past(bg, 1, 48)}) == MissedRide);
  }
  REQUIRE(at(std::array{past(Sick, 1, 48)}) == std::nullopt);
  REQUIRE(at(std::array{past(BusinessTrip, 72, 48)}) == std::nullopt);
}

TEST_CASE("events::six_vehicle_kinds_parse_and_rule") {
  for (const auto& [k, s, lo, hi] : VEHICLES) {
    REQUIRE(as_str(k) == s);
    REQUIRE(EventKind_parse(s) == k);
    REQUIRE(std::ranges::contains(EventKind_ALL, k));
    REQUIRE(category(k) == EventCategory::Mid);
    REQUIRE(place(k) == Place::Outdoor);
    const Rule r = rule(k);
    REQUIRE(std::abs(r.weight - 1.0) < E);
    REQUIRE(r.cooldown_hours == 48);
    REQUIRE(lasts(k, 0.0) == Duration::hours(lo));
    REQUIRE(lasts(k, 0.999) == Duration::hours(hi));
    REQUIRE((!may_be_offline(k) && !is_photo(k) && !speaks_emotionally(k)));
    REQUIRE(is_told(k, 1, PersonaTraits{}));
    REQUIRE(fits(k, Setting::Modern));
    REQUIRE(fits(k, Setting::Fantasy) == (k == OnABoat));
  }
}

TEST_CASE("events::the_vehicles_come_up_only_on_a_trip") {
  const PersonaTraits p;
  for (const auto& vehicle : VEHICLES) {
    const EventKind k = std::get<0>(vehicle);
    const auto at = [&p, k](std::span<const PastEvent> h) {
      return pick_with(p, std::nullopt, 1, h, std::array{k}, rolls(0.0, 0.0));
    };
    REQUIRE(at({}) == std::nullopt);
    for (const EventKind bg : {ShortTrip, LongTrip, HometownVisit, TravelingTogether}) {
      REQUIRE(at(std::array{past(bg, 1, 48)}) == k);
    }
    REQUIRE(at(std::array{past(BusinessTrip, 1, 48)}) ==
            (k != OnACruise ? std::optional<EventKind>{k} : std::nullopt));
    REQUIRE(at(std::array{past(Sick, 1, 48)}) == std::nullopt);
    REQUIRE(at(std::array{past(ShortTrip, 72, 48)}) == std::nullopt);
  }
  const PersonaTraits fantasy{.setting = Setting::Fantasy};
  for (const auto& vehicle : VEHICLES) {
    const EventKind k = std::get<0>(vehicle);
    const auto got = pick_with(fantasy, std::nullopt, 1, std::array{past(ShortTrip, 1, 48)},
                               std::array{k}, rolls(0.0, 0.0));
    REQUIRE(got == (k == OnABoat ? std::optional<EventKind>{k} : std::nullopt));
  }
}

// Spec 2026-11-19-vehicles-actions-species-design.md §3.
TEST_CASE("events::on_the_road_is_drawn_only_in_a_fantasy_world") {
  const std::array trip{past(ShortTrip, 1, 48)};
  const PersonaTraits modern{.prefer_events = {OnTheRoad}};
  const PersonaTraits fantasy{.setting = Setting::Fantasy};
  REQUIRE(pick_with(modern, std::nullopt, 1, trip, std::array{OnTheRoad}, rolls(0.0, 0.0)) ==
          std::nullopt);
  REQUIRE(pick_with(fantasy, std::nullopt, 1, trip, std::array{OnTheRoad}, rolls(0.0, 0.0)) ==
          OnTheRoad);
  REQUIRE(EventKind_parse("on_the_road") == OnTheRoad);
  REQUIRE(!follows(BusinessTrip, OnTheRoad));
  REQUIRE(follows(ShortTrip, OnTheRoad));
}

// Spec 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §5.
TEST_CASE("events::the_two_rides_mirror_on_a_bus") {
  const PersonaTraits p;
  const auto cases =
      std::to_array<std::tuple<EventKind, std::string_view, std::int64_t, std::int64_t>>({
          {OnATaxi, "on_a_taxi", 1, 1},
          {OnACarriage, "on_a_carriage", 1, 3},
      });
  for (const auto& [k, name, lo, hi] : cases) {
    REQUIRE(as_str(k) == name);
    REQUIRE(EventKind_parse(name) == k);
    REQUIRE(to_value(k).get<std::string>() == name);
    REQUIRE(
        (std::ranges::contains(EventKind_ALL, k) && !std::ranges::contains(EventKind_SPECIAL, k)));
    REQUIRE(category(k) == category(OnABus));
    REQUIRE(category(k) == EventCategory::Mid);
    REQUIRE(std::abs(rule(k).weight - rule(OnABus).weight) < E);
    REQUIRE(std::abs(rule(k).weight - 1.0) < E);
    REQUIRE(rule(k).cooldown_hours == rule(OnABus).cooldown_hours);
    REQUIRE(rule(k).cooldown_hours == 48);
    REQUIRE(place(k) == place(OnABus));
    REQUIRE(place(k) == Place::Outdoor);
    REQUIRE(same_background(k, OnABus));
    REQUIRE(same_background(k, MissedRide));
    REQUIRE(is_told(k, 0, p) == is_told(OnABus, 0, p));
    REQUIRE(is_told(k, 0, p));
    REQUIRE(is_offline(k, p) == is_offline(OnABus, p));
    REQUIRE(!may_be_offline(k));
    REQUIRE(is_photo(k) == is_photo(OnABus));
    REQUIRE(!is_photo(k));
    REQUIRE(speaks_emotionally(k) == speaks_emotionally(OnABus));
    REQUIRE(!speaks_emotionally(k));
    REQUIRE(!is_shared(k));
    REQUIRE(lasts(k, 0.0) == Duration::hours(lo));
    REQUIRE(lasts(k, 0.999) == Duration::hours(hi));
    // No gate, no `follows` row, ruled out by no background.
    for (std::uint8_t rung = 0; rung <= 4; ++rung) {
      REQUIRE(passes_gate(k, rung, p, false));
    }
    for (const EventKind other : every()) {
      REQUIRE(!follows(other, k));
      REQUIRE(!rules_out(other, k));
    }
    // Nameable in `prefer_events`, as every `mid` kind is.
    const PersonaTraits fond{.prefer_events = {k}};
    REQUIRE(std::abs(preference_factor(k, fond) - PREFERENCE_FACTOR) < E);
  }
  REQUIRE((fits(OnATaxi, Setting::Modern) && !fits(OnATaxi, Setting::Fantasy)));
  REQUIRE((fits(OnACarriage, Setting::Fantasy) && !fits(OnACarriage, Setting::Modern)));
}

TEST_CASE("events::the_two_rides_come_up_on_any_trip_in_their_own_world") {
  const PersonaTraits fantasy{.setting = Setting::Fantasy};
  const auto cases = std::to_array<std::tuple<EventKind, PersonaTraits, PersonaTraits>>({
      {OnATaxi, PersonaTraits(), fantasy},
      {OnACarriage, fantasy, PersonaTraits()},
  });
  for (const auto& [k, p, other] : cases) {
    const auto at = [k](const PersonaTraits& persona, std::span<const PastEvent> h) {
      return pick_with(persona, std::nullopt, 1, h, std::array{k}, rolls(0.0, 0.0));
    };
    REQUIRE(at(p, {}) == std::nullopt);
    for (const EventKind bg :
         {BusinessTrip, ShortTrip, LongTrip, HometownVisit, TravelingTogether}) {
      REQUIRE(at(p, std::array{past(bg, 1, 48)}) == k);
      REQUIRE(at(other, std::array{past(bg, 1, 48)}) == std::nullopt);
    }
    REQUIRE(at(p, std::array{past(Sick, 1, 48)}) == std::nullopt);
    REQUIRE(at(p, std::array{past(ShortTrip, 72, 48)}) == std::nullopt);
  }
}

// Spec 2026-12-09-world-classes-six-together-actions-leaf-makeup-thunder-design.md §6.1.
TEST_CASE("events::makeup_and_changing_are_hers_alone") {
  const PersonaTraits her = female();
  const PersonaTraits him;
  const auto cases = std::to_array<std::tuple<EventKind, std::string_view, double, std::int64_t>>({
      {DoingMakeup, "doing_makeup", 2.0, 24},
      {ChangingClothes, "changing_clothes", 2.0, 12},
  });
  for (const auto& [k, name, weight, cooldown] : cases) {
    REQUIRE(as_str(k) == name);
    REQUIRE(EventKind_parse(name) == k);
    REQUIRE(to_value(k).get<std::string>() == name);
    REQUIRE(
        (std::ranges::contains(EventKind_ALL, k) && !std::ranges::contains(EventKind_SPECIAL, k)));
    REQUIRE(category(k) == EventCategory::Short);
    REQUIRE(place(k) == Place::Indoor);
    REQUIRE(needs_background(k) == std::nullopt);
    REQUIRE(std::abs(rule(k).weight - weight) < E);
    REQUIRE(rule(k).cooldown_hours == cooldown);
    REQUIRE(lasts(k, 0.0) == Duration::minutes(30));
    REQUIRE(lasts(k, 0.999) == Duration::minutes(30));
    REQUIRE(is_told(k, 0, her));
    REQUIRE((!is_offline(k, her) && !may_be_offline(k)));
    REQUIRE((!is_photo(k) && !speaks_emotionally(k)));
    REQUIRE(!is_shared(k));
    REQUIRE(together_group(k) == std::nullopt);
    for (const std::uint8_t rung : std::array<std::uint8_t, 2>{1, 3}) {
      REQUIRE(passes_gate(k, rung, her, false));
      REQUIRE(!passes_gate(k, rung, him, true));
    }
    for (const EventKind background : {Hospitalized, PostSurgery, TravelingTogether}) {
      REQUIRE(!rules_out(background, k));
    }
  }
}

// Spec 2026-12-09-world-classes-six-together-actions-leaf-makeup-thunder-design.md §7: thunder only
// while rain is her newest event and ended within the hour.
TEST_CASE("events::thunder_needs_rain_to_be_her_newest_event") {
  const auto thunder = [](std::span<const PastEvent> history) {
    return pick(history, std::array{Thundering}, rolls(0.0, 0.0));
  };
  // Rain of an hour that ended 1, 60 and 61 minutes ago.
  REQUIRE(thunder(std::array{past_minutes(Raining, 61, 60)}) == Thundering);
  REQUIRE(thunder(std::array{past_minutes(Raining, 120, 60)}) == Thundering);
  REQUIRE(thunder(std::array{past_minutes(Raining, 121, 60)}) == std::nullopt);
  // Something started after the rain: no thunder.
  const PastEvent rain = past_minutes(Raining, 70, 60);
  REQUIRE(thunder(std::array{rain, past_minutes(Reading, 5, 2)}) == std::nullopt);
  REQUIRE(thunder(std::array{rain, past_minutes(ShortTrip, 5, std::int64_t{24} * 60)}) ==
          std::nullopt);
  // A trip that began before the rain and is still under way leaves the rain her newest event.
  REQUIRE(thunder(std::array{past_minutes(ShortTrip, std::int64_t{24} * 60, std::int64_t{48} * 60),
                             rain}) == Thundering);
  // No rain, or snow: no thunder.
  REQUIRE(thunder({}) == std::nullopt);
  REQUIRE(thunder(std::array{past_minutes(Snowing, 70, 60)}) == std::nullopt);
}

// §7: rain weighs thunder three times while it is live.
TEST_CASE("events::rain_weighs_thunder_three_times") {
  const std::array rain{past_minutes(Raining, 70, 60)};
  REQUIRE(std::abs(follow_factor(Thundering, rain, nullptr, now()) - FOLLOW_FACTOR) < E);
  REQUIRE(follows(Raining, Thundering));
  REQUIRE(std::abs(follow_factor(Thundering, {}, nullptr, now()) - 1.0) < E);
}

// §7: short, told, neutral, every world, no gate.
TEST_CASE("events::thunder_is_short_and_told") {
  const PersonaTraits p;
  const EventKind k = Thundering;
  REQUIRE(as_str(k) == "thundering");
  REQUIRE(EventKind_parse("thundering") == k);
  REQUIRE(to_value(k).get<std::string>() == "thundering");
  REQUIRE(
      (std::ranges::contains(EventKind_ALL, k) && !std::ranges::contains(EventKind_SPECIAL, k)));
  REQUIRE(category(k) == EventCategory::Short);
  REQUIRE(place(k) == Place::Neutral);
  REQUIRE(needs_background(k) == std::nullopt);
  REQUIRE(std::abs(rule(k).weight - 2.0) < E);
  REQUIRE(rule(k).cooldown_hours == 24);
  REQUIRE(lasts(k, 0.0) == Duration::minutes(30));
  REQUIRE(lasts(k, 0.999) == Duration::minutes(30));
  REQUIRE(is_told(k, 0, p));
  REQUIRE((!is_offline(k, p) && !may_be_offline(k)));
  REQUIRE((!is_photo(k) && !speaks_emotionally(k) && !is_shared(k)));
  for (const Setting s : Setting_ALL) {
    REQUIRE(fits(k, s));
  }
  for (std::uint8_t rung = 0; rung <= 4; ++rung) {
    REQUIRE(passes_gate(k, rung, p, false));
  }
  for (const EventKind other : every()) {
    REQUIRE(!rules_out(other, k));
  }
}

// Spec 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §4.
TEST_CASE("events::rain_and_snow_are_short_and_told") {
  const PersonaTraits p;
  const auto cases = std::to_array<std::tuple<EventKind, std::string_view, double, int>>({
      {Raining, "raining", 2.0, 24},
      {Snowing, "snowing", 1.0, 48},
  });
  for (const auto& [k, name, weight, cooldown] : cases) {
    REQUIRE(as_str(k) == name);
    REQUIRE(EventKind_parse(name) == k);
    REQUIRE(to_value(k).get<std::string>() == name);
    REQUIRE(
        (std::ranges::contains(EventKind_ALL, k) && !std::ranges::contains(EventKind_SPECIAL, k)));
    REQUIRE(category(k) == EventCategory::Short);
    REQUIRE(place(k) == Place::Neutral);
    REQUIRE((fits(k, Setting::Modern) && fits(k, Setting::Fantasy)));
    REQUIRE(needs_background(k) == std::nullopt);
    REQUIRE(std::abs(rule(k).weight - weight) < E);
    REQUIRE(rule(k).cooldown_hours == cooldown);
    REQUIRE(lasts(k, 0.0) == Duration::hours(1));
    REQUIRE(lasts(k, 0.999) == Duration::hours(1));
    REQUIRE(is_told(k, 0, p));
    REQUIRE((!is_offline(k, p) && !may_be_offline(k)));
    REQUIRE((!is_photo(k) && !speaks_emotionally(k)));
    REQUIRE(!is_shared(k));
    for (std::uint8_t rung = 0; rung <= 4; ++rung) {
      REQUIRE(passes_gate(k, rung, p, false));
    }
    // Ruled out by no background (she sees it from a hospital window too), and no row leads to it.
    for (const EventKind other : every()) {
      REQUIRE(!follows(other, k));
      REQUIRE(!rules_out(other, k));
    }
    // The cooldown holds to the hour (in January, when snow is in season).
    const auto at = [&p, k](int ago) {
      return draw_in_month(1, p, std::array{past(k, ago, 1)}, std::array{k}, rolls(0.0, 0.0))
          .has_value();
    };
    REQUIRE(!at(cooldown - 1));
    REQUIRE(at(cooldown));
  }
}

// Spec 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §4: snow is drawn only in
// December, January and February on her clock, whatever the caller names; rain has no season.
TEST_CASE("events::snow_falls_only_in_winter_months") {
  const PersonaTraits modern;
  const PersonaTraits fantasy{.setting = Setting::Fantasy};
  for (std::uint32_t month = 1; month <= 12; ++month) {
    const bool winter = month == 12 || month == 1 || month == 2;
    for (const PersonaTraits* p : {&modern, &fantasy}) {
      for (const Rolls r : {rolls(0.0, 0.0), rolls(0.99, 0.99)}) {
        REQUIRE(draw_in_month(month, *p, {}, std::array{Snowing}, r) ==
                (winter ? std::optional<EventKind>{Snowing} : std::nullopt));
        REQUIRE(draw_in_month(month, *p, {}, std::array{Raining}, r) == Raining);
      }
    }
  }
  // Naming both, out of season only the rain is left; in season they share the category by weight,
  // 2 : 1 in `ALL` order.
  for (const Rolls r : {rolls(0.0, 0.0), rolls(0.99, 0.99)}) {
    REQUIRE(draw_in_month(7, modern, {}, std::array{Snowing, Raining}, r) == Raining);
  }
  REQUIRE(draw_in_month(12, modern, {}, std::array{Snowing, Raining}, rolls(0.99, 0.66)) ==
          Raining);
  REQUIRE(draw_in_month(12, modern, {}, std::array{Snowing, Raining}, rolls(0.99, 0.67)) ==
          Snowing);
}

TEST_CASE("events::the_trait_factors_reach_the_draw") {
  const auto pick = [](const PersonaTraits& p, std::span<const EventKind> allowed, double kind) {
    return pick_with(p, std::nullopt, 3, {}, allowed, rolls(0.0, kind));
  };
  {
    // `reading` 2 and `gaming` 2, in `ALL` order: 2 : 2 neutral, 6 : 2 with `love`, 2/3 : 2 with
    // `dislike`.
    const auto reader = [](Taste reading) { return PersonaTraits{.reading = reading}; };
    const std::array both{Reading, Gaming};
    REQUIRE(pick(reader(Taste::Neutral), both, 0.6) == Gaming);
    REQUIRE(pick(reader(Taste::Love), both, 0.6) == Reading);
    REQUIRE(pick(reader(Taste::Neutral), both, 0.3) == Reading);
    REQUIRE(pick(reader(Taste::Dislike), both, 0.3) == Gaming);
  }
  {
    // `admiring_scenery` 2 then `taking_selfie` 2.
    const auto vain = [](bool narcissistic) { return PersonaTraits{.narcissistic = narcissistic}; };
    const std::array both{AdmiringScenery, TakingSelfie};
    REQUIRE(pick(vain(false), both, 0.3) == AdmiringScenery);
    REQUIRE(pick(vain(true), both, 0.3) == TakingSelfie);
  }
  {
    // `admiring_scenery` 2 then `want_hot_spring` 1: a third of it with `fear_heat`.
    const auto wary = [](bool fear_heat) { return PersonaTraits{.fear_heat = fear_heat}; };
    const std::array both{AdmiringScenery, WantHotSpring};
    REQUIRE(pick(wary(false), both, 0.7) == WantHotSpring);
    REQUIRE(pick(wary(true), both, 0.7) == AdmiringScenery);
  }
}

// Spec 2026-11-19-vehicles-actions-species-design.md §5.
TEST_CASE("events::a_machine_never_draws_the_period_kinds") {
  PersonaTraits machine = female();
  machine.machine = true;
  machine.period = false;
  // Even an anchor inside the scare window gives a machine nothing.
  const CycleRows cycle = cycle_of(due_tomorrow());
  for (const EventKind k : {Period, PeriodScare, PregnancyScare}) {
    const CycleRows rows = k == Period ? CycleRows() : cycle;
    const auto kind = [&rows, k](const PersonaTraits& p) {
      return drawn_kind(draw_cycle(p, rows, {}, std::array{k}, 3, rolls(0.0, 0.0)));
    };
    REQUIRE(kind(machine) == std::nullopt);
    REQUIRE(kind(female()) == k);
  }
  for (const EventKind k : {Sick, SawBag}) {
    REQUIRE(pick_with(machine, std::nullopt, 3, {}, std::array{k}, rolls(0.0, 0.0)) == k);
  }
}

// Spec 2026-11-20-together-actions-state-in-picture-and-genome-routes-design.md §4.
TEST_CASE("events::using_toilet_is_a_drawn_half_hour_indoor_short_kind") {
  REQUIRE(as_str(UsingToilet) == "using_toilet");
  REQUIRE(EventKind_parse("using_toilet") == UsingToilet);
  REQUIRE(to_value(UsingToilet).get<std::string>() == "using_toilet");
  REQUIRE(std::ranges::contains(EventKind_ALL, UsingToilet));
  REQUIRE(!std::ranges::contains(EventKind_SPECIAL, UsingToilet));
  REQUIRE(category(UsingToilet) == EventCategory::Short);
  REQUIRE(place(UsingToilet) == Place::Indoor);
  const Rule r = rule(UsingToilet);
  REQUIRE(std::abs(r.weight - 1.0) < E);
  REQUIRE(r.cooldown_hours == 12);
  REQUIRE(lasts(UsingToilet, 0.0) == Duration::minutes(30));
  REQUIRE(lasts(UsingToilet, 0.99) == Duration::minutes(30));
}

TEST_CASE("events::using_toilet_fits_both_worlds_and_is_told_not_offline") {
  REQUIRE(fits(UsingToilet, Setting::Modern));
  REQUIRE(fits(UsingToilet, Setting::Fantasy));
  const PersonaTraits none;
  REQUIRE(!is_offline(UsingToilet, none));
  REQUIRE(!may_be_offline(UsingToilet));
  REQUIRE(!is_photo(UsingToilet));
  REQUIRE(!speaks_emotionally(UsingToilet));
  REQUIRE(!is_false_alarm(UsingToilet));
  REQUIRE(!is_background(UsingToilet));
  REQUIRE(!std::ranges::contains(offline_kinds(none), UsingToilet));
  for (std::uint8_t rung = 0; rung <= 3; ++rung) {
    REQUIRE(is_told(UsingToilet, rung, none));
    REQUIRE(is_told(UsingToilet, rung, female()));
  }
  for (const PersonaTraits& persona : {PersonaTraits(), female()}) {
    for (std::uint8_t rung = 0; rung <= 3; ++rung) {
      REQUIRE(pick_with(persona, std::nullopt, rung, {}, std::array{UsingToilet},
                        rolls(0.0, 0.0)) == UsingToilet);
    }
  }
  const PersonaTraits fantasy{.setting = Setting::Fantasy};
  REQUIRE(pick_with(fantasy, std::nullopt, 0, {}, std::array{UsingToilet}, rolls(0.0, 0.0)) ==
          UsingToilet);
}

// Spec 2026-11-20-together-actions-state-in-picture-and-genome-routes-design.md §4.
TEST_CASE("events::a_machine_never_draws_using_toilet") {
  const PersonaTraits machine_only{.machine = true};
  PersonaTraits female_machine = female();
  female_machine.machine = true;
  for (const PersonaTraits& traits : {machine_only, female_machine}) {
    REQUIRE(pick_with(traits, std::nullopt, 3, {}, std::array{UsingToilet}, rolls(0.0, 0.0)) ==
            std::nullopt);
  }
  for (const PersonaTraits& traits : {PersonaTraits(), female()}) {
    REQUIRE(pick_with(traits, std::nullopt, 3, {}, std::array{UsingToilet}, rolls(0.0, 0.0)) ==
            UsingToilet);
  }
  // A machine still draws any other short kind.
  const PersonaTraits machine{.machine = true};
  REQUIRE(pick_with(machine, std::nullopt, 3, {}, std::array{Bathing}, rolls(0.0, 0.0)) == Bathing);
}

TEST_CASE("events::the_period_trait_gates_period_and_its_scare") {
  PersonaTraits no_period = female();
  no_period.period = false;
  // The trait alone decides, not gender: a persona the card gives a period draws it.
  const PersonaTraits card_period{.period = true};
  for (const EventKind k : {Period, PeriodScare}) {
    // The scare also needs an anchor whose due moment is near.
    const CycleRows cycle = k == Period ? CycleRows() : cycle_of(due_tomorrow());
    const auto kind = [&cycle, k](const PersonaTraits& p) {
      return drawn_kind(draw_cycle(p, cycle, {}, std::array{k}, 3, rolls(0.0, 0.0)));
    };
    REQUIRE(kind(no_period) == std::nullopt);
    REQUIRE(kind(card_period) == k);
  }
  // `pregnancy_scare` keeps reading gender.
  REQUIRE(pick_with(card_period, std::nullopt, 3, {}, std::array{PregnancyScare},
                    rolls(0.0, 0.0)) == std::nullopt);
  REQUIRE(pick_with(no_period, std::nullopt, 3, {}, std::array{PregnancyScare}, rolls(0.0, 0.0)) ==
          PregnancyScare);
}

// Spec 2026-11-28-dance-massage-and-passion-actions-design.md §4.2, §5.
TEST_CASE("events::the_three_dance_and_massage_kinds") {
  const auto cases = std::to_array<std::tuple<EventKind, std::string_view, std::int64_t>>({
      {NakedDancingTogether, "naked_dancing_together", 60},
      {MassagingTogether, "massaging_together", 30},
      {NakedMassagingTogether, "naked_massaging_together", 30},
  });
  for (const auto& [k, name, minutes] : cases) {
    REQUIRE(std::ranges::contains(EventKind_SPECIAL, k));
    REQUIRE(as_str(k) == name);
    REQUIRE(EventKind_parse(name) == k);
    REQUIRE(category(k) == EventCategory::Short);
    REQUIRE(place(k) == Place::Neutral);
    REQUIRE((fits(k, Setting::Modern) && fits(k, Setting::Fantasy)));
    REQUIRE(!is_wet(k));
    REQUIRE(is_shared(k));
    for (const double roll : {0.0, 0.999}) {
      REQUIRE(lasts(k, roll).num_minutes() == minutes);
    }
  }
  REQUIRE(std::ranges::contains(EventKind_ENDS_ON_CHEMISTRY_DROP, NakedDancingTogether));
  REQUIRE(std::ranges::contains(EventKind_ENDS_ON_CHEMISTRY_DROP, NakedMassagingTogether));
  REQUIRE(!std::ranges::contains(EventKind_ENDS_ON_CHEMISTRY_DROP, MassagingTogether));
}

// Six together kinds that mirror existing ones (spec 2026-11-28-dives-ski-and-surf-together-
// design.md): each has every property of its model but its name, for a nude kind its clothed
// counterpart and, for a clothed kind, its group (thrill).
TEST_CASE("events::the_dives_the_ski_and_the_surf_mirror_their_models") {
  const PersonaTraits persona;
  const auto cases = std::to_array<std::tuple<EventKind, std::string_view, EventKind>>({
      {ScubaDivingTogether, "scuba_diving_together", SwimmingTogether},
      {SurfingTogether, "surfing_together", SwimmingTogether},
      // Spec 2026-12-13-five-accessories-shoes-six-card-keys-two-worlds-windsurf-five-life-events-
      // served-model-and-card-v1-7-3-design.md §8.
      {WindsurfingTogether, "windsurfing_together", SwimmingTogether},
      {SkiingTogether, "skiing_together", HikingTogether},
      {FreeDivingTogether, "free_diving_together", SkinnyDippingTogether},
      {NakedSurfingTogether, "naked_surfing_together", SkinnyDippingTogether},
      {NakedSkiingTogether, "naked_skiing_together", NakedHikingTogether},
  });
  for (const auto& [kind, wire, model] : cases) {
    REQUIRE(as_str(kind) == wire);
    REQUIRE(EventKind_parse(wire) == kind);
    REQUIRE(std::ranges::contains(EventKind_SPECIAL, kind));
    REQUIRE(!std::ranges::contains(EventKind_ALL, kind));
    // The one property the three clothed kinds do not take from their model: they are thrill (spec
    // 2026-12-05-fkk-and-thrill-moves-design.md §4).
    const bool thrill = kind == ScubaDivingTogether || kind == SurfingTogether ||
                        kind == WindsurfingTogether || kind == SkiingTogether;
    const std::optional<ActionGroup> group =
        thrill ? std::optional<ActionGroup>{ActionGroup::Thrill} : together_group(model);
    REQUIRE(together_group(kind) == group);
    REQUIRE(category(kind) == category(model));
    REQUIRE(slot(kind) == slot(model));
    REQUIRE(place(kind) == place(model));
    REQUIRE(is_wet(kind) == is_wet(model));
    REQUIRE(is_shared(kind) == is_shared(model));
    REQUIRE(is_offline(kind, persona) == is_offline(model, persona));
    REQUIRE(speaks_emotionally(kind) == speaks_emotionally(model));
    for (const double roll : {0.0, 1.0}) {
      REQUIRE(lasts(kind, roll) == lasts(model, roll));
    }
    REQUIRE(std::ranges::contains(EventKind_ENDS_ON_CHEMISTRY_DROP, kind) ==
            std::ranges::contains(EventKind_ENDS_ON_CHEMISTRY_DROP, model));
    REQUIRE(std::ranges::contains(EventKind_HOLDS_BACK_INTIMATE_ASKS, kind) ==
            std::ranges::contains(EventKind_HOLDS_BACK_INTIMATE_ASKS, model));
  }
  REQUIRE(clothed_counterpart(FreeDivingTogether) == ScubaDivingTogether);
  REQUIRE(clothed_counterpart(NakedSurfingTogether) == SurfingTogether);
  REQUIRE(clothed_counterpart(NakedSkiingTogether) == SkiingTogether);
  for (const EventKind clothed :
       {ScubaDivingTogether, SurfingTogether, WindsurfingTogether, SkiingTogether}) {
    REQUIRE(clothed_counterpart(clothed) == std::nullopt);
    REQUIRE(together_group(clothed) == ActionGroup::Thrill);
  }
}

// Spec 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md
// §4: each of the four has every property of the kind it mirrors. None is drawn, world-bound or in
// water.
TEST_CASE("events::the_four_together_kinds_of_v2_11_3_mirror_their_models") {
  const auto cases = std::to_array<std::tuple<EventKind, EventKind, std::string_view>>({
      {FarmingTogether, CampingTogether, "farming_together"},
      {CatchingFishTogether, HikingTogether, "catching_fish_together"},
      {NakedCatchingFishTogether, NakedHikingTogether, "naked_catching_fish_together"},
      {EatingSeafoodTogether, BarbecuingTogether, "eating_seafood_together"},
  });
  for (const auto& [kind, model, wire] : cases) {
    REQUIRE(as_str(kind) == wire);
    REQUIRE(EventKind_parse(wire) == kind);
    REQUIRE((std::ranges::contains(EventKind_SPECIAL, kind) &&
             !std::ranges::contains(EventKind_ALL, kind)));
    REQUIRE(together_group(kind) == together_group(model));
    REQUIRE(category(kind) == category(model));
    REQUIRE(slot(kind) == slot(model));
    REQUIRE(place(kind) == place(model));
    REQUIRE(is_shared(kind) == is_shared(model));
    REQUIRE(!speaks_emotionally(kind));
    for (const double roll : {0.0, 0.5, 0.99}) {
      REQUIRE(lasts(kind, roll) == lasts(model, roll));
    }
    REQUIRE(has_naturism_counterpart(kind) == has_naturism_counterpart(model));
    for (const bool compatible : {true, false}) {
      REQUIRE(undressed_by_fkk(kind, true, compatible) ==
              undressed_by_fkk(model, true, compatible));
    }
    REQUIRE(std::ranges::contains(EventKind_ENDS_ON_CHEMISTRY_DROP, kind) ==
            std::ranges::contains(EventKind_ENDS_ON_CHEMISTRY_DROP, model));
    REQUIRE(!std::ranges::contains(EventKind_HOLDS_BACK_INTIMATE_ASKS, kind));
    REQUIRE(!std::ranges::contains(EventKind_SEX, kind));
    REQUIRE(!is_wet(kind));
    REQUIRE(!may_be_offline(kind));
    for (const Setting s : Setting_ALL) {
      REQUIRE(fits(kind, s));
    }
    for (std::uint8_t rung = 0; rung <= 5; ++rung) {
      REQUIRE(!is_told(kind, rung, PersonaTraits{}));
    }
  }
  for (const EventKind k : {FarmingTogether, CatchingFishTogether, EatingSeafoodTogether}) {
    REQUIRE(together_group(k) == ActionGroup::General);
    REQUIRE(clothed_counterpart(k) == std::nullopt);
  }
  REQUIRE(together_group(NakedCatchingFishTogether) == ActionGroup::Nude);
  REQUIRE(clothed_counterpart(NakedCatchingFishTogether) == CatchingFishTogether);
  // Catching fish is half-and-half under `fkk` for a compatible pair, as a hike is; farming and
  // seafood have no naturism counterpart.
  REQUIRE(undressed_by_fkk(CatchingFishTogether, true, true) == Undress::Half);
  REQUIRE(undressed_by_fkk(CatchingFishTogether, true, false) == std::nullopt);
  for (const EventKind k : {FarmingTogether, EatingSeafoodTogether}) {
    REQUIRE(undressed_by_fkk(k, true, false) == Undress::Naked);
  }
  for (const EventKind k : {FarmingTogether, CatchingFishTogether, NakedCatchingFishTogether}) {
    REQUIRE(lasts(k, 0.0) == Duration::hours(2));
    REQUIRE(lasts(k, 0.99) == Duration::hours(3));
  }
  for (const double roll : {0.0, 0.99}) {
    REQUIRE(lasts(EatingSeafoodTogether, roll) == Duration::hours(1));
  }
}

// Spec 2026-12-06-together-actions-dances-items-habits-and-lucky-color-design.md §2: each of the
// seven has every property of the kind it mirrors, but the ones the spec names. None has a naturism
// twin, so `fkk` leaves both of them bare whatever the pair.
TEST_CASE("events::the_seven_together_kinds_of_v2_10_2_mirror_their_models") {
  const auto cases = std::to_array<std::tuple<EventKind, EventKind, std::string_view>>({
      {DiscoTogether, AdventuringTogether, "disco_together"},
      {RockClimbingTogether, SkiingTogether, "rock_climbing_together"},
      {EatingMushroomsTogether, AdventuringTogether, "eating_mushrooms_together"},
      {SunbathingTogether, SwimmingTogether, "sunbathing_together"},
      {HouseViewingTogether, WalkingTogether, "house_viewing_together"},
      {EatingHotpotTogether, DrinkingTogether, "eating_hotpot_together"},
      {OnHighSpeedRailTogether, HikingTogether, "on_high_speed_rail_together"},
  });
  for (const auto& [kind, model, wire] : cases) {
    REQUIRE(as_str(kind) == wire);
    REQUIRE(EventKind_parse(wire) == kind);
    REQUIRE((std::ranges::contains(EventKind_SPECIAL, kind) &&
             !std::ranges::contains(EventKind_ALL, kind)));
    REQUIRE(together_group(kind) == together_group(model));
    REQUIRE(category(kind) == category(model));
    REQUIRE(slot(kind) == slot(model));
    REQUIRE(place(kind) == place(model));
    REQUIRE(is_shared(kind) == is_shared(model));
    REQUIRE(speaks_emotionally(kind) == speaks_emotionally(model));
    for (const double roll : {0.0, 0.5, 1.0}) {
      REQUIRE(lasts(kind, roll) == lasts(model, roll));
    }
    REQUIRE(clothed_counterpart(kind) == std::nullopt);
    REQUIRE(!has_naturism_counterpart(kind));
    for (const bool compatible : {true, false}) {
      REQUIRE(undressed_by_fkk(kind, true, compatible) == Undress::Naked);
      REQUIRE(undressed_by_fkk(kind, false, compatible) == std::nullopt);
    }
    REQUIRE(!std::ranges::contains(EventKind_ENDS_ON_CHEMISTRY_DROP, kind));
    REQUIRE(!std::ranges::contains(EventKind_HOLDS_BACK_INTIMATE_ASKS, kind));
    const bool modern_only =
        kind == DiscoTogether || kind == HouseViewingTogether || kind == OnHighSpeedRailTogether;
    REQUIRE(fits(kind, Setting::Modern));
    REQUIRE(fits(kind, Setting::Fantasy) == !modern_only);
    // Sunbathing is dressed as a swim but is no water kind.
    REQUIRE(!is_wet(kind));
  }
  REQUIRE(together_group(DiscoTogether) == ActionGroup::Thrill);
  REQUIRE(together_group(SunbathingTogether) == ActionGroup::General);
  REQUIRE(is_wet(SwimmingTogether));
  REQUIRE(lasts(OnHighSpeedRailTogether, 0.0) == Duration::hours(2));
  REQUIRE(lasts(OnHighSpeedRailTogether, 1.0) == Duration::hours(3));
}

// Spec 2026-12-09-world-classes-six-together-actions-leaf-makeup-thunder-design.md §4.1: placed,
// never drawn, each as a kind of its group and length.
TEST_CASE("events::the_six_together_kinds_of_this_batch_mirror_their_models") {
  const auto cases = std::to_array<std::tuple<EventKind, EventKind, std::string_view>>({
      {SparringTogether, PlayingWithFireTogether, "sparring_together"},
      {QuarrelingTogether, WalkingTogether, "quarreling_together"},
      {CarBuyingTogether, HouseViewingTogether, "car_buying_together"},
      {CampingTogether, HikingTogether, "camping_together"},
      {BarbecuingTogether, EatingHotpotTogether, "barbecuing_together"},
      {HuntingTogether, AdventuringTogether, "hunting_together"},
  });
  for (const auto& [kind, model, wire] : cases) {
    REQUIRE(as_str(kind) == wire);
    REQUIRE(EventKind_parse(wire) == kind);
    REQUIRE((std::ranges::contains(EventKind_SPECIAL, kind) &&
             !std::ranges::contains(EventKind_ALL, kind)));
    REQUIRE(together_group(kind) == together_group(model));
    REQUIRE(category(kind) == category(model));
    REQUIRE(slot(kind) == slot(model));
    REQUIRE(place(kind) == place(model));
    REQUIRE(is_shared(kind) == is_shared(model));
    REQUIRE(!speaks_emotionally(kind));
    for (const double roll : {0.0, 0.5, 0.99}) {
      REQUIRE(lasts(kind, roll) == lasts(model, roll));
    }
    REQUIRE(clothed_counterpart(kind) == std::nullopt);
    REQUIRE(!has_naturism_counterpart(kind));
    for (const bool compatible : {true, false}) {
      REQUIRE(undressed_by_fkk(kind, true, compatible) == Undress::Naked);
    }
    REQUIRE(!std::ranges::contains(EventKind_ENDS_ON_CHEMISTRY_DROP, kind));
    REQUIRE(!std::ranges::contains(EventKind_HOLDS_BACK_INTIMATE_ASKS, kind));
    REQUIRE(!is_wet(kind));
  }
  for (const EventKind k : {SparringTogether, HuntingTogether}) {
    REQUIRE(together_group(k) == ActionGroup::Thrill);
  }
  for (const EventKind k :
       {QuarrelingTogether, CarBuyingTogether, CampingTogether, BarbecuingTogether}) {
    REQUIRE(together_group(k) == ActionGroup::General);
  }
  REQUIRE(lasts(CampingTogether, 0.0) == Duration::hours(2));
  REQUIRE(lasts(HuntingTogether, 0.99) == Duration::hours(3));
  REQUIRE(lasts(SparringTogether, 0.5) == Duration::hours(1));
}

// Spec 2026-12-08-card-v1-6-cooking-treats-and-meal-invitations-design.md §3.1, §4.1: each of the
// four has every property of the kind it mirrors. All fit both worlds, none is wet, none has a
// naturism twin, so `fkk` leaves both of them bare whatever the pair.
TEST_CASE("events::the_four_together_kinds_of_card_v1_6_mirror_their_models") {
  const auto cases = std::to_array<std::tuple<EventKind, EventKind, std::string_view>>({
      {EatingTogether, DrinkingTogether, "eating_together"},
      {DrinkingMilkTeaTogether, DrinkingTogether, "drinking_milk_tea_together"},
      {CookingTogether, EatingHotpotTogether, "cooking_together"},
      {FormalDinnerTogether, OnHighSpeedRailTogether, "formal_dinner_together"},
  });
  for (const auto& [kind, model, wire] : cases) {
    REQUIRE(as_str(kind) == wire);
    REQUIRE(EventKind_parse(wire) == kind);
    REQUIRE((std::ranges::contains(EventKind_SPECIAL, kind) &&
             !std::ranges::contains(EventKind_ALL, kind)));
    REQUIRE(together_group(kind) == together_group(model));
    REQUIRE(category(kind) == category(model));
    REQUIRE(slot(kind) == slot(model));
    REQUIRE(place(kind) == place(model));
    REQUIRE(is_shared(kind) == is_shared(model));
    REQUIRE(speaks_emotionally(kind) == speaks_emotionally(model));
    for (const double roll : {0.0, 0.5, 1.0}) {
      REQUIRE(lasts(kind, roll) == lasts(model, roll));
    }
    REQUIRE(clothed_counterpart(kind) == std::nullopt);
    REQUIRE(!has_naturism_counterpart(kind));
    for (const bool compatible : {true, false}) {
      REQUIRE(undressed_by_fkk(kind, true, compatible) == Undress::Naked);
      REQUIRE(undressed_by_fkk(kind, false, compatible) == std::nullopt);
    }
    REQUIRE(!std::ranges::contains(EventKind_ENDS_ON_CHEMISTRY_DROP, kind));
    REQUIRE(!std::ranges::contains(EventKind_HOLDS_BACK_INTIMATE_ASKS, kind));
    REQUIRE(fits(kind, Setting::Modern));
    REQUIRE(fits(kind, Setting::Fantasy));
    REQUIRE(!is_wet(kind));
  }
  REQUIRE(together_group(FormalDinnerTogether) == ActionGroup::General);
  REQUIRE(lasts(FormalDinnerTogether, 0.0) == Duration::hours(2));
  REQUIRE(lasts(FormalDinnerTogether, 1.0) == Duration::hours(3));
  for (const double roll : {0.0, 1.0}) {
    REQUIRE(lasts(EatingTogether, roll) == Duration::hours(1));
  }
}

// §2.2: a kind fits when any place among her worlds has it, and a kind no place has does not; a
// premise brings no list, and two premises alone read `modern`'s; the four clothes kinds fit none
// with `unclothed` among them. Order changes nothing.
TEST_CASE("events::several_worlds_unite_what_their_places_have") {
  for (const Setting s : Setting_ALL) {
    REQUIRE(is_premise(s) == std::ranges::contains(PREMISES, s));
  }
  for (const Setting a : Setting_ALL) {
    for (const Setting b : Setting_ALL) {
      if (a == b) {
        continue;
      }
      const Worlds both = worlds_of({a, b});
      const bool clothed = has_clothes(a) && has_clothes(b);
      REQUIRE(both.has_clothes() == clothed);
      for (const EventKind k : every()) {
        // With no place, `ancient`, then `nature`, then `modern` gives the list; two premises give
        // the fight over any place (spec
        // 2026-12-12-worlds-into-premises-eight-premises-card-v1-7-2-
        // and-event-cue-absence-design.md §5.1, §5.3).
        Setting lister = Setting::Modern;
        for (const Setting s : {Setting::Ancient, Setting::Nature}) {
          if (s == a || s == b) {
            lister = s;
            break;
          }
        }
        const auto fighter = [](Setting s) {
          return s == Setting::UncannyPowers || s == Setting::CrimeCity;
        };
        const bool fights = k == FightingTogether && (fighter(a) || fighter(b));
        bool places = false;
        if (!is_premise(a) && !is_premise(b)) {
          places = fits(k, a) || fits(k, b);
        } else if (!is_premise(a)) {
          places = fits(k, a);
        } else if (!is_premise(b)) {
          places = fits(k, b);
        } else {
          places = fits(k, lister);
        }
        const bool united = fights || places;
        // A world without weapons takes the fight from the other too (spec 2026-12-10-one-pass-
        // over-the-worlds-the-nature-class-world-rules-four-give-items-and-two-life-events-
        // design.md §5.1).
        const bool forbidden = k == FightingTogether && !(has_weapons(a) && has_weapons(b));
        const bool want =
            ((std::ranges::contains(CLOTHES_KINDS, k) && !clothed) || forbidden) ? false : united;
        REQUIRE(fits(k, both) == want);
        REQUIRE(fits(k, worlds_of({b, a})) == want);
      }
    }
  }
  // `fantasy` has no plane and `modern` no road on foot: together, both.
  const Worlds mixed = worlds_of({Setting::Fantasy, Setting::Modern});
  REQUIRE((!fits(OnAPlane, Setting::Fantasy) && !fits(OnTheRoad, Setting::Modern)));
  REQUIRE((fits(OnAPlane, mixed) && fits(OnTheRoad, mixed)));
  // A kind none of them has still does not fit.
  const Worlds old =
      worlds_of({Setting::Paleolithic, Setting::DawnOfCreation, Setting::Rainforest});
  REQUIRE((!fits(OnAPlane, old) && !fits(Gaming, old)));
  // `dream` has every bound kind, so its composite has them all.
  const Worlds dreamt = worlds_of({Setting::Paleolithic, Setting::Dream});
  for (const EventKind k : WORLD_BOUND) {
    REQUIRE(fits(k, dreamt));
  }
  // What a world merely lacks is no prohibition: `communist_utopia` with `modern` shops and meets
  // the police.
  const Worlds commune = worlds_of({Setting::CommunistUtopia, Setting::Modern});
  for (const EventKind k : {OutShopping, PoliceEncounter, SawBag, WantToQuitJob}) {
    REQUIRE(!fits(k, Setting::CommunistUtopia));
    REQUIRE(fits(k, commune));
  }
  // A premise over a place brings none of `modern`'s kinds: `shang` with `unclothed` fits what
  // `shang` fits, less the clothes kinds.
  for (const Worlds& bare : {
           worlds_of({Setting::Shang, Setting::Unclothed}),
           worlds_of({Setting::Unclothed, Setting::Shang}),
           worlds_of({Setting::EternalNight, Setting::Shang, Setting::Unclothed}),
       }) {
    REQUIRE((fits(OnAPlane, Setting::Unclothed) && fits(TakingSelfie, Setting::Unclothed)));
    REQUIRE((!fits(OnAPlane, bare) && !fits(TakingSelfie, bare)));
    for (const EventKind k : every()) {
      REQUIRE(fits(k, bare) ==
              (fits(k, Setting::Shang) && !std::ranges::contains(CLOTHES_KINDS, k)));
    }
  }
  // Each listless premise alone fits what its own list gives it, `modern`'s for every one but the
  // clothes kinds of `unclothed`.
  for (const Setting premise : LISTLESS) {
    for (const EventKind k : every()) {
      const bool bare = premise == Setting::Unclothed && std::ranges::contains(CLOTHES_KINDS, k);
      REQUIRE(fits(k, premise) == (fits(k, Setting::Modern) && !bare));
    }
  }
  // Premises with no place among them read `modern`'s list.
  for (const Worlds& premises : {
           worlds_of({Setting::Unclothed, Setting::EternalNight}),
           worlds_of({Setting::Modern, Setting::Unclothed}),
           worlds_of({Setting::Artists, Setting::Unclothed, Setting::EternalDay}),
       }) {
    for (const EventKind k : every()) {
      REQUIRE(fits(k, premises) ==
              (fits(k, Setting::Modern) && !std::ranges::contains(CLOTHES_KINDS, k)));
    }
  }
  // A third and a fifth member count as the first two do.
  const Worlds five = worlds_of({
      Setting::Paleolithic,
      Setting::DawnOfCreation,
      Setting::Rainforest,
      Setting::Vikings,
      Setting::Modern,
  });
  REQUIRE(fits(OnAPlane, five));
  // The draw reads them.
  const auto draws = [](const Worlds& worlds, EventKind k) {
    PersonaTraits p = female();
    p.setting = worlds;
    p.prefer_events = {k};
    return pick_with(p, std::nullopt, 3, {}, std::array{k}, rolls(0.0, 0.0));
  };
  REQUIRE(draws(old, Gaming) == std::nullopt);
  REQUIRE(draws(Setting::CommunistUtopia, SawBag) == std::nullopt);
  REQUIRE(draws(commune, SawBag) == SawBag);
  REQUIRE(draws(five, Gaming) == Gaming);
}

// §2.2: a member's prohibition holds for the composite, whatever the other members have and in
// either order.
TEST_CASE("events::a_world_without_clothes_or_toilets_holds_for_them_all") {
  for (const Worlds& worlds : {
           worlds_of({Setting::Shang, Setting::Unclothed}),
           worlds_of({Setting::Unclothed, Setting::Shang}),
           worlds_of({Setting::Modern, Setting::Dream, Setting::Unclothed}),
       }) {
    REQUIRE(!worlds.has_clothes());
    REQUIRE(worlds.has_toilets());
    for (const EventKind k : CLOTHES_KINDS) {
      REQUIRE(!fits(k, worlds));
      PersonaTraits p = female();
      p.setting = worlds;
      p.prefer_events = {k};
      REQUIRE(pick_romantic_as(p, std::array{k}) == std::nullopt);
    }
    // The rest of what her worlds have is still drawn.
    REQUIRE(fits(WatchingShow, worlds));
  }
  // With clothes in every member the four are drawn as today.
  PersonaTraits clothed = female();
  clothed.setting = worlds_of({Setting::Shang, Setting::Modern});
  for (const EventKind k : CLOTHES_KINDS) {
    REQUIRE(pick_romantic_as(clothed, std::array{k}) == k);
  }

  for (const Worlds& worlds : {
           worlds_of({Setting::Modern, Setting::NoToilets}),
           worlds_of({Setting::NoToilets, Setting::Modern}),
       }) {
    REQUIRE(!worlds.has_toilets());
    REQUIRE(worlds.has_clothes());
    const PersonaTraits p{.setting = worlds};
    for (std::uint8_t rung = 0; rung <= 3; ++rung) {
      REQUIRE(pick_with(p, std::nullopt, rung, {}, std::array{UsingToilet}, rolls(0.0, 0.0)) ==
              std::nullopt);
    }
    REQUIRE(pick_with(p, std::nullopt, 3, {}, std::array{Bathing}, rolls(0.0, 0.0)) == Bathing);
  }
  const PersonaTraits plumbed{.setting = worlds_of({Setting::Modern, Setting::Paleolithic})};
  REQUIRE(pick_with(plumbed, std::nullopt, 0, {}, std::array{UsingToilet}, rolls(0.0, 0.0)) ==
          UsingToilet);
}

// Spec 2026-12-10-card-v1-7-composite-worlds-world-system-follows-the-card-and-four-keys-design.md
// §4: `lucky` weighs the three mishap kinds a third, an unlucky card three times, and no other
// kind.
TEST_CASE("events::lucky_scales_the_three_mishap_kinds") {
  const auto with = [](std::optional<bool> lucky) { return PersonaTraits{.lucky = lucky}; };
  for (const EventKind k : every()) {
    const bool mishap = k == GotBumped || k == GotLost || k == MissedRide;
    const double lucky = mishap ? 1.0 / PREFERENCE_FACTOR : 1.0;
    const double unlucky = mishap ? PREFERENCE_FACTOR : 1.0;
    REQUIRE(std::abs(lucky_factor(k, with(true)) - lucky) < E);
    REQUIRE(std::abs(lucky_factor(k, with(false)) - unlucky) < E);
    REQUIRE(std::abs(lucky_factor(k, with(std::nullopt)) - 1.0) < E);
    // No other factor of the card reads the key.
    for (const std::optional<bool> card : {std::optional<bool>{true}, std::optional<bool>{false}}) {
      REQUIRE(std::abs(trait_factor(k, with(card)) - 1.0) < E);
      REQUIRE(std::abs(hygienic_factor(k, with(card)) - 1.0) < E);
    }
  }
  // Draw order is `ALL` order: GotBumped 1, PonderingLife 2.
  const std::array both{GotBumped, PonderingLife};
  const auto at = [&both](const PersonaTraits& p, double k) {
    return pick_ever(p, false, both, rolls(0.0, k));
  };
  // unset: 1, 2 — GotBumped below 1/3.
  REQUIRE(at(with(std::nullopt), 0.3) == GotBumped);
  REQUIRE(at(with(std::nullopt), 0.4) == PonderingLife);
  // true: 1/3, 2 — GotBumped below 1/7.
  REQUIRE(at(with(true), 0.1) == GotBumped);
  REQUIRE(at(with(true), 0.2) == PonderingLife);
  // false: 3, 2 — GotBumped below .6.
  REQUIRE(at(with(false), 0.5) == GotBumped);
  REQUIRE(at(with(false), 0.7) == PonderingLife);
}

// §5.4: with `always_raining` among her worlds `raining` weighs three times and `snowing` is never
// drawn, winter or not; no other world and no other kind is touched.
TEST_CASE("events::it_always_rains_and_never_snows_in_always_raining") {
  const auto in_worlds = [](std::span<const Setting> settings) {
    return PersonaTraits{.setting = Worlds::of(settings)};
  };
  const std::array wet{
      in_worlds(std::array{Setting::AlwaysRaining}),
      in_worlds(std::array{Setting::Modern, Setting::AlwaysRaining}),
      in_worlds(std::array{Setting::AlwaysRaining, Setting::Fantasy, Setting::PoliceState}),
  };
  for (const PersonaTraits& p : wet) {
    REQUIRE(std::abs(world_factor(Raining, p) - PREFERENCE_FACTOR) < E);
    for (const EventKind k : every()) {
      if (k != Raining) {
        REQUIRE(std::abs(world_factor(k, p) - 1.0) < E);
      }
    }
    for (std::uint32_t month = 1; month <= 12; ++month) {
      for (const Rolls r : {rolls(0.0, 0.0), rolls(0.99, 0.99)}) {
        REQUIRE(draw_in_month(month, p, {}, std::array{Snowing}, r) == std::nullopt);
        REQUIRE(draw_in_month(month, p, {}, std::array{Snowing, Raining}, r) == Raining);
      }
    }
  }
  for (const Setting s : Setting_ALL) {
    // Under the sea there is no weather at all (spec 2026-12-13-five-accessories-shoes-six-card-
    // keys-two-worlds-windsurf-five-life-events-served-model-and-card-v1-7-3-design.md §7).
    if (s == Setting::AlwaysRaining || s == Setting::Undersea) {
      continue;
    }
    const PersonaTraits p = in_worlds(std::array{s});
    REQUIRE(std::abs(world_factor(Raining, p) - 1.0) < E);
    REQUIRE(std::abs(world_factor(Snowing, p) - 1.0) < E);
    REQUIRE(draw_in_month(1, p, {}, std::array{Snowing}, rolls(0.0, 0.0)) == Snowing);
    REQUIRE(draw_in_month(7, p, {}, std::array{Snowing}, rolls(0.0, 0.0)) == std::nullopt);
  }
  // Draw order is `ALL` order: PonderingLife 2, Raining 2 or 6.
  const std::array both{PonderingLife, Raining};
  const auto at = [&both](const PersonaTraits& p, double k) {
    return pick_ever(p, false, both, rolls(0.0, k));
  };
  const PersonaTraits dry;
  REQUIRE(at(dry, 0.4) == PonderingLife);
  REQUIRE(at(dry, 0.6) == Raining);
  REQUIRE(at(wet[0], 0.2) == PonderingLife);
  REQUIRE(at(wet[0], 0.3) == Raining);
}

// §5.4: `flash_of_inspiration` and `creating` weigh three times each with `artists` among her
// worlds; no other world and no other kind is touched.
TEST_CASE("events::the_creative_kinds_weigh_more_among_artists") {
  const auto in_worlds = [](std::span<const Setting> settings) {
    return PersonaTraits{.setting = Worlds::of(settings)};
  };
  const auto all_settings = std::to_array<std::vector<Setting>>({
      {Setting::Artists},
      {Setting::Shang, Setting::Artists},
      {Setting::Artists, Setting::Modern, Setting::PoliceState},
  });
  for (const std::vector<Setting>& settings : all_settings) {
    const PersonaTraits p = in_worlds(settings);
    for (const EventKind k : every()) {
      const double want = k == FlashOfInspiration || k == Creating ? PREFERENCE_FACTOR : 1.0;
      REQUIRE(std::abs(world_factor(k, p) - want) < E);
    }
  }
  for (const Setting s : Setting_ALL) {
    if (s == Setting::Artists) {
      continue;
    }
    const PersonaTraits p = in_worlds(std::array{s});
    for (const EventKind k : {FlashOfInspiration, Creating}) {
      REQUIRE(std::abs(world_factor(k, p) - 1.0) < E);
    }
  }
  // Draw order is `ALL` order: PonderingLife 2, Creating 2 or 6.
  const std::array both{PonderingLife, Creating};
  const auto at = [&both](const PersonaTraits& p, double k) {
    return pick_ever(p, false, both, rolls(0.0, k));
  };
  const PersonaTraits plain;
  REQUIRE(at(plain, 0.4) == PonderingLife);
  REQUIRE(at(plain, 0.6) == Creating);
  const PersonaTraits artist = in_worlds(std::array{Setting::Artists});
  REQUIRE(at(artist, 0.2) == PonderingLife);
  REQUIRE(at(artist, 0.3) == Creating);
}

// §7: short, told, never offline, no picture, no gate, every world; the idea lasts half an hour
// anywhere, the creating an hour indoors.
TEST_CASE("events::the_two_creative_kinds_are_short_and_told") {
  const PersonaTraits p;
  const auto cases = std::to_array<std::tuple<EventKind, std::string_view, std::int64_t, Place>>({
      {FlashOfInspiration, "flash_of_inspiration", 30, Place::Neutral},
      {Creating, "creating", 60, Place::Indoor},
  });
  for (const auto& [k, name, minutes, where] : cases) {
    REQUIRE(as_str(k) == name);
    REQUIRE(EventKind_parse(name) == k);
    REQUIRE(to_value(k).get<std::string>() == name);
    REQUIRE(
        (std::ranges::contains(EventKind_ALL, k) && !std::ranges::contains(EventKind_SPECIAL, k)));
    REQUIRE(category(k) == EventCategory::Short);
    REQUIRE(slot(k) == Slot::Foreground);
    REQUIRE(place(k) == where);
    REQUIRE(needs_background(k) == std::nullopt);
    REQUIRE(std::abs(rule(k).weight - 2.0) < E);
    REQUIRE(rule(k).cooldown_hours == 24);
    for (const double roll : {0.0, 0.999}) {
      REQUIRE(lasts(k, roll) == Duration::minutes(minutes));
    }
    for (std::uint8_t rung = 0; rung <= 4; ++rung) {
      REQUIRE(is_told(k, rung, p));
      REQUIRE(is_told(k, rung, female()));
      REQUIRE(passes_gate(k, rung, p, false));
    }
    REQUIRE((!is_offline(k, p) && !is_offline(k, female())));
    REQUIRE(!may_be_offline(k));
    REQUIRE((!is_photo(k) && !speaks_emotionally(k)));
    REQUIRE(!is_shared(k));
    REQUIRE(dressing_undress(k, Taste::Neutral) == std::nullopt);
    for (const Setting s : Setting_ALL) {
      REQUIRE(fits(k, s));
    }
    // No background rules it out, and each is drawn with no history.
    for (const EventKind other : every()) {
      REQUIRE(!rules_out(other, k));
    }
    const PersonaTraits she = female();
    const auto personas = std::to_array<std::pair<const PersonaTraits*, std::uint8_t>>({
        {&p, 0},
        {&she, 3},
    });
    for (const auto& [persona, rung] : personas) {
      REQUIRE(pick_with(*persona, std::nullopt, rung, {}, std::array{k}, rolls(0.0, 0.0)) == k);
    }
    // The cooldown holds to the hour.
    const auto at = [&p, k](int ago) {
      return pick_with(p, std::nullopt, 0, std::array{past(k, ago, 1)}, std::array{k},
                       rolls(0.0, 0.0));
    };
    REQUIRE(at(23) == std::nullopt);
    REQUIRE(at(24) == k);
  }
}

// §10.1: the police come three times as often for a persona who loves stealing, by her card or by
// `crime_city`, and as often as before for anyone else.
TEST_CASE("events::a_thief_meets_the_police_more_often") {
  const PersonaTraits thief{.loves_stealing = true};
  REQUIRE(std::abs(trait_factor(PoliceEncounter, thief) - PREFERENCE_FACTOR) < E);
  REQUIRE(std::abs(trait_factor(PoliceEncounter, PersonaTraits{}) - 1.0) < E);
  for (const EventKind k : every()) {
    if (k != PoliceEncounter) {
      REQUIRE(std::abs(trait_factor(k, thief) - 1.0) < E);
    }
  }
  // As her worlds read the key.
  const Worlds city = worlds_of({Setting::CrimeCity});
  REQUIRE((city.loves_stealing(std::nullopt) && !city.loves_stealing(false)));
  // Draw order is `ALL` order: PoliceEncounter 1 or 3, AnimalEncounter 3.
  const std::array both{PoliceEncounter, AnimalEncounter};
  const auto at = [&both](const PersonaTraits& p, double k) {
    return pick_ever(p, false, both, rolls(0.0, k));
  };
  REQUIRE(at(PersonaTraits{}, 0.3) == AnimalEncounter);
  REQUIRE(at(thief, 0.3) == PoliceEncounter);
}

// §10.3: `taken_away` is placed by a declined `bail_out`, never drawn and never told; she is out of
// reach for its twelve hours, whoever she is.
TEST_CASE("events::taken_away_is_special_and_offline_for_twelve_hours") {
  REQUIRE(as_str(TakenAway) == "taken_away");
  REQUIRE(EventKind_parse("taken_away") == TakenAway);
  REQUIRE((std::ranges::contains(EventKind_SPECIAL, TakenAway) &&
           !std::ranges::contains(EventKind_ALL, TakenAway)));
  REQUIRE(EventKind_SPECIAL.size() == 69);
  REQUIRE(category(TakenAway) == EventCategory::Mid);
  REQUIRE(slot(TakenAway) == Slot::Foreground);
  REQUIRE(place(TakenAway) == Place::Neutral);
  REQUIRE(may_be_offline(TakenAway));
  for (const PersonaTraits& p : {PersonaTraits(), female()}) {
    REQUIRE(is_offline(TakenAway, p));
    for (std::uint8_t rung = 0; rung <= 4; ++rung) {
      REQUIRE(!is_told(TakenAway, rung, p));
    }
  }
  for (const double roll : {0.0, 0.5, 0.999}) {
    REQUIRE(lasts(TakenAway, roll) == Duration::hours(12));
  }
  REQUIRE(std::abs(rule(TakenAway).weight) < E);
  REQUIRE((!is_shared(TakenAway) && !is_wet(TakenAway)));
  REQUIRE(together_group(TakenAway) == std::nullopt);
  for (const Setting s : Setting_ALL) {
    REQUIRE(fits(TakenAway, s));
  }
}

// Spec 2026-12-13-five-accessories-shoes-six-card-keys-two-worlds-windsurf-five-life-events-served-
// model-and-card-v1-7-3-design.md §9.1: short, told, never offline, no picture, no gate, no
// emotional tone.
TEST_CASE("events::the_five_kinds_of_v3_0_3_are_short_and_told") {
  const PersonaTraits p;
  const auto cases =
      std::to_array<std::tuple<EventKind, std::string_view, double, int, std::int64_t, Place>>({
          {WatchingTv, "watching_tv", 2.0, 12, 60, Place::Indoor},
          {ListeningToRadio, "listening_to_radio", 2.0, 24, 30, Place::Neutral},
          {ReadingNewspaper, "reading_newspaper", 1.0, 24, 30, Place::Neutral},
          {WantToPlayWater, "want_to_play_water", 1.0, 72, 60, Place::Outdoor},
          {WantToSwim, "want_to_swim", 1.0, 72, 60, Place::Neutral},
      });
  for (const auto& [k, name, weight, cooldown, minutes, where] : cases) {
    REQUIRE(as_str(k) == name);
    REQUIRE(EventKind_parse(name) == k);
    REQUIRE(to_value(k).get<std::string>() == name);
    REQUIRE(
        (std::ranges::contains(EventKind_ALL, k) && !std::ranges::contains(EventKind_SPECIAL, k)));
    REQUIRE(category(k) == EventCategory::Short);
    REQUIRE(slot(k) == Slot::Foreground);
    REQUIRE(place(k) == where);
    REQUIRE(needs_background(k) == std::nullopt);
    REQUIRE(std::abs(rule(k).weight - weight) < E);
    REQUIRE(rule(k).cooldown_hours == cooldown);
    for (const double roll : {0.0, 0.999}) {
      REQUIRE(lasts(k, roll) == Duration::minutes(minutes));
    }
    for (std::uint8_t rung = 0; rung <= 4; ++rung) {
      REQUIRE(is_told(k, rung, p));
      REQUIRE(passes_gate(k, rung, p, false));
    }
    REQUIRE((!is_offline(k, p) && !is_offline(k, female())));
    REQUIRE(!may_be_offline(k));
    REQUIRE((!is_photo(k) && !speaks_emotionally(k)));
    REQUIRE(!is_shared(k));
    for (const EventKind other : every()) {
      REQUIRE(!rules_out(other, k));
    }
    // No need moves it.
    for (const NeedLevel level : {NeedLevel::Low, NeedLevel::Mid, NeedLevel::High}) {
      const Needs n{
          .social = level,
          .emotional = level,
          .outing = level,
          .indulgence = level,
      };
      REQUIRE(std::abs(needs_factor(k, &n) - 1.0) < E);
      REQUIRE(std::abs(indulgence_factor(k, &n) - 1.0) < E);
    }
    REQUIRE(pick_with(p, std::nullopt, 0, {}, std::array{k}, rolls(0.0, 0.0)) == k);
    const auto at = [&p, k](int ago) {
      return pick_with(p, std::nullopt, 0, std::array{past(k, ago, 1)}, std::array{k},
                       rolls(0.0, 0.0));
    };
    REQUIRE(at(cooldown - 1) == std::nullopt);
    REQUIRE(at(cooldown) == k);
  }
  REQUIRE(EventKind_ALL.size() == 92);
  // The two wishes fit every world.
  for (const Setting s : Setting_ALL) {
    REQUIRE((fits(WantToPlayWater, s) && fits(WantToSwim, s)));
  }
  // In hospital or after surgery she turns to the three, as to a book or a game; nothing else leads
  // to any of the five.
  const std::array five{
      WatchingTv, ListeningToRadio, ReadingNewspaper, WantToPlayWater, WantToSwim,
  };
  for (const EventKind prior : every()) {
    for (const EventKind k : five) {
      const bool want = (prior == Hospitalized || prior == PostSurgery) &&
                        (k == WatchingTv || k == ListeningToRadio || k == ReadingNewspaper);
      REQUIRE(follows(prior, k) == want);
      REQUIRE(!follows(k, prior));
    }
  }
}

// §7: an idea makes creating three times as likely while it is live, and creating is drawn without
// one; nothing leads to the idea, and creating leads nowhere.
TEST_CASE("events::an_idea_leads_to_creating") {
  REQUIRE(follows(FlashOfInspiration, Creating));
  for (const EventKind other : every()) {
    REQUIRE(!follows(other, FlashOfInspiration));
    REQUIRE(!follows(Creating, other));
    REQUIRE(follows(other, Creating) == (other == FlashOfInspiration));
    REQUIRE(follows(FlashOfInspiration, other) == (other == Creating));
  }
  const std::array idea{past_minutes(FlashOfInspiration, 40, 30)};
  REQUIRE(std::abs(follow_factor(Creating, idea, nullptr, now()) - FOLLOW_FACTOR) < E);
  REQUIRE(std::abs(follow_factor(Creating, {}, nullptr, now()) - 1.0) < E);
  REQUIRE(std::abs(FOLLOW_FACTOR - 3.0) < E);
  // Draw order is `ALL` order: PonderingLife 2, Creating 2 or 6.
  const std::array both{PonderingLife, Creating};
  const auto at = [&both](std::span<const PastEvent> history, double k) {
    return pick_with(PersonaTraits(), std::nullopt, 0, history, both, rolls(0.0, k));
  };
  REQUIRE(at({}, 0.4) == PonderingLife);
  REQUIRE(at({}, 0.6) == Creating);
  REQUIRE(at(idea, 0.2) == PonderingLife);
  REQUIRE(at(idea, 0.3) == Creating);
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
  REQUIRE(clothing_line(Setting::NoUnderwear) == NO_UNDERWEAR_LINE);
  REQUIRE(clothing_line(Setting::NoOuterwear) == NO_OUTERWEAR_LINE);
  REQUIRE(clothing_line(Setting::LeafClothes) == LEAF_CLOTHES_LINE);
  for (const Setting s : NATURE_PLACES) {
    REQUIRE(clothing_line(s) == NATURE_LINE);
  }
  for (const Setting s : Setting_ALL) {
    if (s != Setting::NoUnderwear && s != Setting::NoOuterwear && s != Setting::LeafClothes &&
        !std::ranges::contains(NATURE_PLACES, s)) {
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
  const Value one = "shang";
  REQUIRE(Worlds::from_card(&one) == std::optional<Worlds>{Worlds(Setting::Shang)});
  const Value several = Value::array({"fantasy", 7, "no_such_world", "shang", "fantasy", nullptr});
  REQUIRE(Worlds::from_card(&several) == worlds_of({Setting::Fantasy, Setting::Shang}));
  REQUIRE(Worlds::from_card(nullptr) == std::nullopt);
  const Value unknown = "no_such_world";
  REQUIRE(Worlds::from_card(&unknown) == std::nullopt);
  const Value empty = Value::array();
  REQUIRE(Worlds::from_card(&empty) == std::nullopt);
  const Value none = nullptr;
  REQUIRE(Worlds::from_card(&none) == std::nullopt);
  const Value number = 3;
  REQUIRE(Worlds::from_card(&number) == std::nullopt);
  const Value object = Value::object({{"setting", "shang"}});
  REQUIRE(Worlds::from_card(&object) == std::nullopt);
}
