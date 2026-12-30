// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `ToneInputs`, `decide_tone` and `decide_turn_tone` (`pipeline/stream.rs`): which tone
// a turn's reply is written in, from the chances it has and its rolls.

#include "eros/core/tone.hpp"

#include <array>
#include <optional>

namespace eros::server::pipeline {

// The chance of each tone, none when the turn makes no roll for it.
struct ToneChances {
  std::optional<double> mean = std::nullopt;
  std::optional<double> drowsy = std::nullopt;
  std::optional<double> erotic = std::nullopt;
  // An action she always answers in the `emotional` tone, without a roll.
  bool listed_emotional = false;
  std::optional<double> emotional = std::nullopt;
  std::optional<double> focused = std::nullopt;

  bool operator==(const ToneChances&) const = default;
};

// One roll in [0, 1) for each tone: mean, drowsy, erotic, emotional, focused.
using ToneRolls = std::array<double, 5>;

// The first tone, in that order, whose roll wins; `Default` when all that were made lost, and none
// when none was made.
std::optional<core::Tone> decide_tone(const ToneChances& chances, const ToneRolls& rolls);

} // namespace eros::server::pipeline
