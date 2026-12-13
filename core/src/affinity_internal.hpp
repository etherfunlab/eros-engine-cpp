// SPDX-License-Identifier: MIT
#pragma once

// The private items of `affinity` that its tests read.

namespace eros::core {

// Tier upper bounds on a line's score from 0 up. Widening by design: easy early, a grind near the
// top. Tier 1 = [0, T1), 2 = [T1, T2), 3 = [T2, T3), 4 = [T3, T4), 5 = [T4, 1]. Tunable. The tiers
// below zero are in `signed_tier`.
inline constexpr double TIER1_HI = 0.15;
inline constexpr double TIER2_HI = 0.35;
inline constexpr double TIER3_HI = 0.62;
inline constexpr double TIER4_HI = 0.9;

} // namespace eros::core
