// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `prompt.rs`, her clothing when it comes off or is asked for: the strip ladder, the
// answers of an `ask_wear`, the coat and the half undress, and what a picture of a passion act
// shows. The lines of the water, the sauna and her world are in prompt.hpp.

#include "prompt/action.hpp"
#include "prompt/prompt.hpp"
#include "routes/user_gender.hpp"

#include "eros/core/events_fwd.hpp"
#include "eros/core/types_fwd.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eros::server::prompt {

// How far she undresses on an accepted `ask_strip`, by the pair's chemistry tier. A persona who is
// not female has nothing to cover at tier 3.
std::string_view strip_rung(std::uint8_t chem_tier, Wearer wearer);

// Her clothing on a turn whose `ask_strip` she accepted: 自己 and the rung. At tier 1 a named
// outfit is still on and is named; from tier 2 it is off.
std::string self_stripped_clothing(std::uint8_t chem_tier, Wearer wearer,
                                   std::optional<std::string_view> outfit);

// What the answers of an `ask_strip` mean at this chemistry tier: how far a yes goes.
Outcomes ask_strip_outcomes(std::uint8_t chem_tier, Wearer wearer);

// What the answers of an `ask_wear` or an `ask_wear_accessory` mean; nullopt for every other
// action.
std::optional<Outcomes> ask_wear_outcomes(const core::UserAction& a);

// Her clothing on a turn whose `strip` she accepted: 「衣服被对方脱掉了」, over a named outfit
// 「「{outfit}」被对方脱掉了」.
std::string stripped_clothing(std::optional<std::string_view> outfit);

// Her clothing on a `strip` event: 「刚把衣服脱了」, or 「刚把「{outfit}」脱了」.
std::string undressed_clothing(std::optional<std::string_view> outfit);

// What a 1:1 picture of a passion act shows: her `[此刻穿着]`, and the `[亲密]` section naming who
// leads and what the user wears. `kept` is set when `her_clothing` is the line the act keeps her
// in (`remain_clothing: true`).
struct Intimacy {
  std::string her_clothing;
  std::string section;
  bool kept;

  bool operator==(const Intimacy&) const = default;
};

// Who leads a passion act: `active` when given; otherwise the persona when a female user is with a
// male persona, and the user in any other case.
core::Party leader(std::optional<core::Party> active, std::optional<routes::UserGender> user,
                   Wearer persona);

// `base` on her, half undone.
std::string half_undressed(std::string_view base);

// What she is shown wearing when `line`, her clothing, is half undone: `half_undressed` over it,
// over 「衣服」 when it is blank or missing. A naked line, 「半裸」 and a line already half undone
// stay as they are.
std::string half_over(std::optional<std::string_view> line);

// The engine's naked line as a persona who fears the cold is shown in it.
inline constexpr std::string_view COAT_LINE = "身上只披着一件外套，里面什么都没穿";

// Whether `line` says she is naked: `NOTHING_ON`, or `COAT_LINE`, which counts as naked wherever
// the engine asks.
bool is_naked_line(std::string_view line);

// Whether a persona who fears the cold (`cold`) keeps a coat over `line`, the engine's clothing in
// the event `kind`: the line is `NOTHING_ON` and the event is neither wet nor sunbathing. Whether
// she was stripped since the event began is the caller's read.
bool coat_applies(std::string_view line, core::EventKind kind, bool cold);

// The picture of the passion act `act` (null for her own ask's row: the defaults).
// `remain_clothing: true` keeps her in `had_on`, what she was shown wearing before the act, or
// 「穿着衣服」 when nothing is known, half undone with `fkk`; the user's side is naked when hers
// is. Every other shape reads neither `had_on` nor `fkk`.
Intimacy intimacy(const core::UserAction* act, bool fkk, std::optional<std::string_view> had_on,
                  std::optional<routes::UserGender> user, Wearer persona);

} // namespace eros::server::prompt
