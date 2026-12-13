// SPDX-License-Identifier: MIT
#pragma once

// The private items of `events` that its tests call.

#include "eros/core/events_fwd.hpp"

#include <cstdint>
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

} // namespace eros::core
