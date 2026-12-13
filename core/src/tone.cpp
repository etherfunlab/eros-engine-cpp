// SPDX-License-Identifier: MIT
#include "eros/core/tone.hpp"

#include "eros/core/events.hpp"
#include "eros/core/needs.hpp"

#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace eros::core {

namespace {

// A persona whose `moody` key is `true` draws `emotional` this many times as often; `false`, this
// many times less.
constexpr double MOODY_FACTOR = 3.0;
// Applied once when she is craving or wants to be cared about, whichever of the two holds.
constexpr double NEEDS_FACTOR = 3.0;
// Applied when the pair is romantically compatible.
constexpr double COMPATIBLE_FACTOR = 2.0;

// The lowest chemistry tier at which the everyday draw is made.
constexpr std::uint8_t EVERYDAY_MIN_CHEM_TIER = 3;
// The lowest chemistry tier at which a persona whose card says `is_virgin = true` is `erotic` at
// all, at a fixed moment or in everyday chat. The card's key alone decides: having had sex since
// does not lift it (the tone reads the key as character, the event draw as a fact).
constexpr std::uint8_t VIRGIN_MIN_CHEM_TIER = 4;

// Whether the incident under way lets the everyday draw roll (spec §5): none, or one of the desire
// kinds, or a naturism- or passion-group kind.
bool everyday_foreground_allows(std::optional<EventKind> foreground) {
  if (!foreground) {
    return true;
  }
  const EventKind k = *foreground;
  switch (k) {
  case EventKind::SuddenDesire:
  case EventKind::Strip:
  case EventKind::Streaking:
  case EventKind::JustHaveSex:
  case EventKind::Masturbating:
    return true;
  default:
    break;
  }
  const std::optional<ActionGroup> group = together_group(k);
  return group == ActionGroup::Nude || group == ActionGroup::Sex;
}

} // namespace

std::string_view as_str(Tone self) {
  switch (self) {
  case Tone::Default:
    return "default";
  case Tone::Emotional:
    return "emotional";
  case Tone::Focused:
    return "focused";
  case Tone::Erotic:
    return "erotic";
  case Tone::Mean:
    return "mean";
  case Tone::Drowsy:
    return "drowsy";
  }
  throw std::logic_error("enumerator out of range");
}

bool on_emotional_template(Tone self) {
  return self == Tone::Emotional || self == Tone::Erotic || self == Tone::Drowsy;
}

bool on_focused_template(Tone self) { return self == Tone::Focused || self == Tone::Mean; }

double emotional_probability(double base, std::optional<bool> moody, const Needs* needs,
                             bool compatible) {
  double moody_factor = 1.0;
  if (moody == true) {
    moody_factor = MOODY_FACTOR;
  } else if (moody == false) {
    moody_factor = 1.0 / MOODY_FACTOR;
  }
  const bool in_need = needs != nullptr && (needs->emotional == NeedLevel::High ||
                                            needs->indulgence == NeedLevel::High);
  const double needs_factor = in_need ? NEEDS_FACTOR : 1.0;
  const double compatible_factor = compatible ? COMPATIBLE_FACTOR : 1.0;
  return std::fmin(base * moody_factor * needs_factor * compatible_factor, 1.0);
}

Tone draw(double p, double roll) {
  if (roll < p) {
    return Tone::Emotional;
  }
  return Tone::Default;
}

bool at_work(std::optional<EventKind> background, std::optional<EventKind> foreground) {
  return foreground == EventKind::TempWork ||
         (background == EventKind::BusinessTrip && !foreground.has_value());
}

std::optional<double> focused_probability(double key, std::optional<EventKind> background,
                                          std::optional<EventKind> foreground,
                                          Employment employed) {
  if (key <= 0.0) {
    return std::nullopt;
  }
  if (at_work(background, foreground)) {
    return key;
  }
  if (employed == Employment::FullTime && !foreground.has_value()) {
    return CAREER_MINDED_P;
  }
  return std::nullopt;
}

Tone draw_focused(double p, double roll) {
  if (roll < p) {
    return Tone::Focused;
  }
  return Tone::Default;
}

bool EroticGate::open() const {
  return key > 0.0 && compatible && !cold_war && (!is_virgin || chem_tier >= VIRGIN_MIN_CHEM_TIER);
}

std::optional<double> fixed_erotic_probability(const EroticGate& gate) {
  if (gate.open()) {
    return gate.key;
  }
  return std::nullopt;
}

std::optional<double> everyday_erotic_probability(const EroticGate& gate,
                                                  std::optional<bool> sex_addict,
                                                  std::optional<EventKind> foreground) {
  if (gate.open() && sex_addict == true && gate.chem_tier >= EVERYDAY_MIN_CHEM_TIER &&
      everyday_foreground_allows(foreground)) {
    return STRONG_DESIRE_P;
  }
  return std::nullopt;
}

std::optional<double> mean_probability(double key, bool cold_war) {
  if (key > 0.0 && cold_war) {
    return key;
  }
  return std::nullopt;
}

std::optional<double> drowsy_probability(double key, bool just_woke,
                                         std::optional<EventKind> foreground) {
  if (key > 0.0 && just_woke && !foreground.has_value()) {
    return key;
  }
  return std::nullopt;
}

bool won(double p, double roll) { return roll < p; }

} // namespace eros::core
