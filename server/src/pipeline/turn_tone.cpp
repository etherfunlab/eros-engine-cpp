// SPDX-License-Identifier: MIT
#include "pipeline/turn_tone.hpp"

#include "eros/core/tone.hpp"

#include <optional>

namespace eros::server::pipeline {

std::optional<core::Tone> decide_tone(const ToneChances& chances, const ToneRolls& rolls) {
  const auto won = [](const std::optional<double>& chance, double roll) {
    return chance && core::won(*chance, roll);
  };
  const auto [mean, drowsy, erotic, emotional, focused] = rolls;
  if (won(chances.mean, mean)) {
    return core::Tone::Mean;
  }
  if (won(chances.drowsy, drowsy)) {
    return core::Tone::Drowsy;
  }
  if (won(chances.erotic, erotic)) {
    return core::Tone::Erotic;
  }
  if (chances.listed_emotional || won(chances.emotional, emotional)) {
    return core::Tone::Emotional;
  }
  if (won(chances.focused, focused)) {
    return core::Tone::Focused;
  }
  if (chances.mean || chances.drowsy || chances.erotic || chances.emotional || chances.focused) {
    return core::Tone::Default;
  }
  return std::nullopt;
}

} // namespace eros::server::pipeline
