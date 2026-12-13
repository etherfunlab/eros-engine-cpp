// SPDX-License-Identifier: MIT
#pragma once

// Ghost decision: should the agent stay silent on this turn?
//
// Score formula and protection rules are deterministic: no LLM call.

#include "eros/core/affinity_fwd.hpp"

#include <cstdint>
#include <optional>

namespace eros::core {

struct GhostSignals {
  std::int64_t message_count;
  std::optional<double> hours_since_last_ghost;

  bool operator==(const GhostSignals&) const = default;
};

enum class GhostDecision : std::uint8_t {
  Ghost,
  Reply,
};

// Pure score: (1-intrigue)*0.4 + (1-patience)*0.4 + tension*0.2, with intrigue and tension read no
// lower than 0, so their two terms stay where a line at 0 puts them. Patience is an endpoint over
// the bond line and reads lower over a negative one.
double score(const Affinity& a);

// The message count below which the persona never goes silent.
inline constexpr std::int64_t GHOST_MIN_MESSAGES = 10;

// True when a ghost is permitted by the HARD-SAFETY protections only (message-count floor,
// anti-streak, cooldown). The score-threshold layer is intentionally excluded: the LLM PDE decides
// ghost-worthiness, while these vetoes always hold. `ghost_streak` is read from `a`;
// `message_count` / `hours_since_last_ghost` from `s` (the same sources `decide` uses).
bool ghost_permitted(const Affinity& a, GhostSignals s);

// Decide whether to ghost: hard-safety protections (via `ghost_permitted`), then the score
// threshold: 0.85 once this session has ghosted at all, else 0.65. The raised bar does NOT decay:
// the branch only asks whether `hours_since_last_ghost` holds a value, and `last_ghost_at` is
// set-only (never cleared), so one ghost raises the bar for the rest of that session.
GhostDecision decide(const Affinity& a, GhostSignals s);

} // namespace eros::core
