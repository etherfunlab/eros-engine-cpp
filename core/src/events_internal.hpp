// SPDX-License-Identifier: MIT
#pragma once

// The private items of `events` that its tests call.

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/needs.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <variant>

namespace eros::core {

inline constexpr std::int64_t DAY = 24;

// How long a kind lasts.
struct Lasts {
  // A fixed length in minutes.
  struct Minutes {
    constexpr explicit Minutes(std::int64_t minutes) : _0{minutes} {}

    std::int64_t _0;
  };
  // Whole hours, drawn uniformly in `lo..=hi`.
  struct Hours {
    constexpr Hours(std::int64_t lo, std::int64_t hi) : _0{lo}, _1{hi} {}

    std::int64_t _0;
    std::int64_t _1;
  };

  std::variant<Minutes, Hours> value;
};

// One kind's place in the second stage (§3.2): relative weight within its
// category, hours before it can happen again, how long it lasts.
struct Rule {
  double weight;
  std::int64_t cooldown_hours;
  Lasts lasts;
};

Rule rule(EventKind kind);

// What a preferred `mid` kind, and a travel-loving persona's `trip`
// category, weigh relative to the base (§4).
inline constexpr double PREFERENCE_FACTOR = 3.0;

// What a kind weighs while an event that leads to it is live (spec
// 2026-10-25-life-events-follow-ons-and-persona-keys-design.md §2.1), per
// live prior.
inline constexpr double FOLLOW_FACTOR = 3.0;

// What a kind weighs while what leads to it in life has never happened
// (spec §3, §4): rare, not impossible.
inline constexpr double UNLIKELY_FACTOR = 0.2;

// The kinds bound to a world: each fits only the worlds that have it
// (`has_bound`). Every other kind fits every world.
inline constexpr std::array<EventKind, 31> WORLD_BOUND{
    EventKind::PoliceEncounter,
    EventKind::Showering,
    EventKind::TakingSelfie,
    EventKind::Gaming,
    EventKind::WatchingShow,
    EventKind::BusinessTrip,
    EventKind::Hospitalized,
    EventKind::PostSurgery,
    EventKind::TempWork,
    EventKind::WantToQuitJob,
    EventKind::OnACruise,
    EventKind::OnABus,
    EventKind::OnATaxi,
    EventKind::OnATrain,
    EventKind::OnAPlane,
    EventKind::Driving,
    EventKind::SawBag,
    EventKind::SawClothes,
    EventKind::OutShopping,
    EventKind::AdmiringArt,
    EventKind::CyclingTogether,
    EventKind::DiscoTogether,
    EventKind::HouseViewingTogether,
    EventKind::OnHighSpeedRailTogether,
    EventKind::OnTheRoad,
    EventKind::OnACarriage,
    EventKind::FightingTogether,
    EventKind::CarBuyingTogether,
    EventKind::WatchingTv,
    EventKind::ListeningToRadio,
    EventKind::ReadingNewspaper,
};

// Whether this world has a kind of `WORLD_BOUND`: its class's base
// list, plus the kinds it adds, minus the kinds it removes; `dream` has
// every one (spec 2026-12-09-world-classes-six-together-actions-leaf-
// makeup-thunder-design.md §2.2, §2.3; spec 2026-12-10-break-up-
// chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md
// §6.1; spec 2026-12-10-one-pass-over-the-worlds-the-nature-class-world-
// rules-four-give-items-and-two-life-events-design.md §3).
bool has_bound(Setting self, EventKind kind);

// The bound kinds every world of the class has unless it removes them
// (§2.2): the list of its namesake world, and `car_buying_together` in
// every class but fantasy (§4.3). The nature class has `modern`'s
// without the disco, the high-speed rail, the gallery and the house
// viewing, and with the road on foot and the carriage (spec 2026-12-10-
// one-pass-over-the-worlds-the-nature-class-world-rules-four-give-items-
// and-two-life-events-design.md §4.1).
std::span<const EventKind> base(WorldClass self);

bool passes_gate(EventKind kind, std::uint8_t rung, const PersonaTraits& persona,
                 bool romance_compatible);

// How the persona's needs scale a kind within its category; 1 without a
// rating.
double needs_factor(EventKind kind, const Needs* needs);

// How the craving for what she's hooked on scales a kind within its
// category (spec 2026-10-28-outing-indulgence-needs-and-habits-design.md
// §5.2): it sends her out and frays her temper. Its own factor, so it
// multiplies with `needs_factor`. 1 without a rating.
double indulgence_factor(EventKind kind, const Needs* needs);

// How `prefer_events` scales a kind in the second stage: `mid` kinds only.
double preference_factor(EventKind kind, const PersonaTraits& persona);

// Whether `prior` makes `kind` likelier while it is live (spec §2.2).
bool follows(EventKind prior, EventKind kind);

// `FOLLOW_FACTOR` once for every distinct live prior of `kind`: under way
// at `now`, or ended within `FOLLOW_WINDOW_HOURS` before it. `latest_period`
// is the period the cycle derives, which has no row in `history` (spec
// 2026-11-24-period-cycle-design.md §7): one more prior, and the same one as
// a `period` row of `history` when both are there; nullptr for none.
double follow_factor(EventKind kind, std::span<const PastEvent> history,
                     const PastEvent* latest_period, Timestamp now);

// `UNLIKELY_FACTOR` for `having_sex` and `just_have_sex` while she is a virgin, and for
// `pregnancy_scare` while she has never had sex (spec §3, §4).
double prior_factor(EventKind kind, const PersonaTraits& persona, bool ever_had_sex);

// How `sex_addict` scales `sudden_desire`, `strip`, `streaking` and
// `just_have_sex` within their category:
// three times or a third as likely. Their gates hold either way.
double sex_addict_factor(EventKind kind, const PersonaTraits& persona);

// How `hygienic` scales the bathing kinds within their category: three
// times or a third as likely.
double hygienic_factor(EventKind kind, const PersonaTraits& persona);

// How `lucky` scales the three mishap kinds within their category (spec
// 2026-12-10-card-v1-7-composite-worlds-world-system-follows-the-card-and-
// four-keys-design.md §4): a third as likely for a lucky persona, three
// times for an unlucky one.
double lucky_factor(EventKind kind, const PersonaTraits& persona);

// How her worlds scale a kind within its category (spec 2026-12-10-one-pass-
// over-the-worlds-the-nature-class-world-rules-four-give-items-and-two-life-
// events-design.md §5.4): `raining` three times with `always_raining` among
// them, and `flash_of_inspiration` and `creating` three times each with
// `artists` among them.
double world_factor(EventKind kind, const PersonaTraits& persona);

// How `employed` scales the work kinds within their category: a third as
// likely for a persona with no job, three times for a full-time one.
double employed_factor(EventKind kind, const PersonaTraits& persona);

// How `moody` scales the thirteen conflict kinds within their category:
// three times or a third as likely.
double moody_factor(EventKind kind, const PersonaTraits& persona);

// How `outdoorsy` scales a kind within its category by its place: three
// times her side's kinds, a third the other side's; neutral kinds and a
// neutral persona are left be.
double outdoorsy_factor(EventKind kind, const PersonaTraits& persona);

// How the card's trait keys scale a kind within its category (spec
// 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §2):
// `reading` weighs the `reading` event three times for `love` and a third
// for `dislike`, `narcissistic` weighs `taking_selfie` three times, and
// `fear_heat` weighs the two kinds that go into the heat (`want_hot_spring`,
// `want_sauna`) a third. A `gaming` platform weighs the `gaming` event
// three times (spec 2026-12-09-card-v1-6-1-design.md §5.3), and an animal she loves
// weighs `animal_encounter` three times, `bird` the `bird_encounter` too
// (§5.4). `sea_activities`, `water`, `tv` and `radio` weigh their kinds as
// `reading` weighs its own, and a persona who `loves_stealing` meets the
// police three times as often (spec 2026-12-13-five-accessories-shoes-six-
// card-keys-two-worlds-windsurf-five-life-events-served-model-and-card-
// v1-7-3-design.md §6, §10.1).
double trait_factor(EventKind kind, const PersonaTraits& persona);

// The backgrounds a kind can happen only during, or nullopt for a kind
// that needs none (spec 2026-11-11-stocks-lost-habit-events-and-just-have-
// sex-design.md §2.1): she gets lost only on a trip; she misses a ride on
// any trip, a business trip included (spec 2026-11-11-outdoorsy-missed-
// ride-and-accept-ends-incident-design.md §3), and is on her way or on the
// road only then (spec 2026-11-16-prune-life-events-design.md §4.2). The
// vehicles ride on any trip, except a cruise, which is never business (spec
// 2026-11-19-vehicles-actions-species-design.md §2); so do a taxi and a
// carriage (spec 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-
// design.md §5).
std::optional<std::span<const EventKind>> needs_background(EventKind kind);

// The hours a kind can last at most.
std::int64_t max_hours(const Lasts& lasts);

// Whether a background rules a foreground kind out (spec
// 2026-10-15-life-events-v2-design.md §3.3; spec 2026-10-16-life-events-
// offline-and-scares-design.md §3.2; spec 2026-10-17-life-events-run-ins-and-
// kind-filters-design.md §2.2): in hospital or recovering from surgery,
// she is not out and about; during her period, a late-period or pregnancy
// scare cannot happen.
bool rules_out(EventKind background, EventKind kind);

} // namespace eros::core
