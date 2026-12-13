// SPDX-License-Identifier: MIT
#include "eros/core/ghost.hpp"

#include "eros/core/affinity.hpp"

#include <cmath>

namespace eros::core {

double score(const Affinity& a) {
  return ((1.0 - std::fmax(a.intrigue, 0.0)) * 0.4) + ((1.0 - a.patience) * 0.4) +
         (std::fmax(a.tension, 0.0) * 0.2);
}

bool ghost_permitted(const Affinity& a, GhostSignals s) {
  if (s.message_count < GHOST_MIN_MESSAGES) {
    return false;
  }
  if (a.ghost_streak >= 2) {
    return false;
  }
  if (s.hours_since_last_ghost.has_value() && *s.hours_since_last_ghost < 1.0) {
    return false;
  }
  return true;
}

GhostDecision decide(const Affinity& a, GhostSignals s) {
  if (!ghost_permitted(a, s)) {
    return GhostDecision::Reply;
  }
  const double threshold = s.hours_since_last_ghost.has_value() ? 0.85 : 0.65;
  if (score(a) > threshold) {
    return GhostDecision::Ghost;
  }
  return GhostDecision::Reply;
}

} // namespace eros::core
