// SPDX-License-Identifier: MIT
#pragma once

// The tone of a chat turn, drawn by the engine and never by the judge (spec
// 2026-11-12-chat-tone-emotional-design.md §3; the `focused` tone is spec
// 2026-11-24-focused-tone-four-together-actions-and-user-gender-design.md §5; the `erotic` tone
// is spec 2026-11-27-erotic-tone-design.md; the `mean` and `drowsy` tones are spec
// 2026-11-28-dessert-soup-taste-habits-mean-and-drowsy-tones-design.md §6–§8).

#include "eros/core/events.hpp"
#include "eros/core/needs.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace eros::core {

// How a turn's reply is written. The default is `Default`, the first enumerator.
enum class Tone : std::uint8_t {
  // The considered reply: history, profile, memories and the affinity conclusions are all in
  // front of the model.
  Default,
  // The least-hint reply: persona, the user's line and little else.
  Emotional,
  // The reply of someone at work: the default request and system prompt keep the history, the
  // memories and the relationship, drop `[feelings]` and `[emotional_context]`, hold
  // `[reply_length]` at the lowest tier and put one work line in `[this_turn]` (spec §5.4).
  Focused,
  // The alluring version of `Emotional`: its template, plus the `[relationship]` block and one
  // line set by the chemistry tier (spec 2026-11-27-erotic-tone-design.md §7).
  Erotic,
  // The reply of someone in a cold war: `Focused`'s prompt, with one line set by the bond tier in
  // place of the work line.
  Mean,
  // The reply of someone who just woke beside the user: `Erotic`'s prompt, with one line set by
  // the chemistry tier in place of the erotic one.
  Drowsy,
};

// The value stored as an assistant row's `metadata.tone`.
std::string_view as_str(Tone self);

// Whether the message is built on the `emotional` template: whatever holds for an `emotional`
// message holds for it (spec 2026-11-27-erotic-tone-design.md §7.3).
bool on_emotional_template(Tone self);

// Whether the message is built as a `focused` one is: the default prompt with one line alone in
// `[this_turn]`, and whatever holds for a `focused` message holds for it.
bool on_focused_template(Tone self);

// The chance that a turn is `emotional`: `base` times the three factors, capped at 1. No needs
// rating counts as no need holding.
double emotional_probability(double base, std::optional<bool> moody, const Needs* needs,
                             bool compatible);

// The tone for a probability `p` and a `roll` in `[0, 1)`.
Tone draw(double p, double roll);

// The chance of a `focused` turn for a full-time persona who is off work with no incident under
// way (spec §5.2, §5.3). The `tones.focused` key switches it on and does not scale it.
inline constexpr double CAREER_MINDED_P = 0.125;

// Whether she is at work (spec §5.1): a `temp_work` incident is under way, or the background is a
// `business_trip` and no incident is.
bool at_work(std::optional<EventKind> background, std::optional<EventKind> foreground);

// The chance that a turn is `focused` (spec §5.3), or nullopt when no roll is made. `key` is
// `tones.focused`; at `0` or below the tone is off. At work the chance is `key`; off work it is
// `CAREER_MINDED_P` for a `full_time` persona with no incident under way; any other turn makes no
// roll.
std::optional<double> focused_probability(double key, std::optional<EventKind> background,
                                          std::optional<EventKind> foreground, Employment employed);

// The tone for a `focused` probability `p` and a `roll` in `[0, 1)`.
Tone draw_focused(double p, double roll);

// The chance of an `erotic` turn in everyday chat for a persona whose card says `sex_addict =
// true` (spec 2026-11-27-erotic-tone-design.md §5). The `tones.erotic` key switches it on and does
// not scale it.
inline constexpr double STRONG_DESIRE_P = 0.125;

// What every `erotic` message is gated on (spec 2026-11-27-erotic-tone-design.md §4.1).
struct EroticGate {
  // `tones.erotic`; at `0` or below the tone is off.
  double key;
  // `scope::romance_compatible` for the message's affinity scope.
  bool compatible;
  bool cold_war;
  // The card's `is_virgin`.
  bool is_virgin;
  // The pair's chemistry tier as the message's prompt reads it.
  std::uint8_t chem_tier;

  bool operator==(const EroticGate&) const = default;

  // The common conditions: the key above 0, a romantically compatible pair, no cold war, and a
  // virgin persona at her floor or above.
  [[nodiscard]] bool open() const;
};

// The chance that a fixed moment is `erotic` (spec §4): `tones.erotic` when the gate is open,
// nullopt (no roll) otherwise.
std::optional<double> fixed_erotic_probability(const EroticGate& gate);

// The chance that an everyday turn is `erotic` (spec §5), or nullopt when no roll is made:
// `STRONG_DESIRE_P` for a `sex_addict = true` persona behind an open gate, at chemistry tier 3 or
// above, with no incident under way or one that allows it.
std::optional<double> everyday_erotic_probability(const EroticGate& gate,
                                                  std::optional<bool> sex_addict,
                                                  std::optional<EventKind> foreground);

// The chance that a turn is `mean`, or nullopt when no roll is made: `key` (`tones.mean`) while
// the session's cold war is on. At `0` or below the tone is off.
std::optional<double> mean_probability(double key, bool cold_war);

// How long after an `EventKind::WAKES_FROM` event ended she still counts as just awake.
inline constexpr std::int64_t WOKE_WITHIN_HOURS = 12;

// The chance that a turn is `drowsy`, or nullopt when no roll is made: `key` (`tones.drowsy`) when
// she just woke beside the user and no incident is under way. At `0` or below the tone is off.
std::optional<double> drowsy_probability(double key, bool just_woke,
                                         std::optional<EventKind> foreground);

// Whether a `roll` in `[0, 1)` wins against the probability `p`.
bool won(double p, double roll);

} // namespace eros::core
