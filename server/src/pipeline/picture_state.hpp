// SPDX-License-Identifier: MIT
#pragma once

// Upstream's "state in pictures" (`pipeline/stream.rs`): what her events say of her in a picture,
// how far they undress her, the `[此刻状态]` the picture composer, the scene director and the scene
// secretary read, and the engine's own clothing for the event she is in.
//
// Every read here fails open: a failed one is warned and counts as nothing found. A cancelled
// caller throws `operation_aborted`.

#include "pipeline/turn.hpp"
#include "prompt/clothing.hpp"
#include "prompt/prompt.hpp"
#include "routes/user_gender.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/events.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>
#include <string>
#include <string_view>

namespace eros::server::pipeline {

// The kinds a picture reads from the events under way, one per slot. The foreground's undress is
// the user's `fkk` alone.
struct PictureKinds {
  std::optional<core::EventKind> background;
  std::optional<core::EventKind> cycle;
  std::optional<prompt::Doing> foreground;
};

// The kinds `current` holds, with the event `starting` this moment, not stored yet, in place of
// what is in its slot. A stored foreground's `fkk` undresses her by `romance_compatible`;
// `starting` carries its own undress. The foreground's text views `current` or `starting`.
PictureKinds picture_kinds(const store::repo::events::CurrentEvents& current,
                           std::optional<prompt::Doing> starting, bool romance_compatible);
PictureKinds picture_kinds(const store::repo::events::CurrentEvents&& current,
                           std::optional<prompt::Doing> starting, bool romance_compatible) = delete;

// How far the foreground `current` holds undresses her: the user's `fkk` on it, else the kind's own
// undress by `decorum`, which is half while she changes clothes or does her makeup. What a reply
// that counts no starting event reads.
std::optional<core::Undress> foreground_undress(const store::repo::events::CurrentEvents& current,
                                                bool romance_compatible, core::Taste decorum);

// How far the foreground of `picture_kinds` undresses her, as `foreground_undress` has it.
std::optional<core::Undress> shown_undress(const std::optional<prompt::Doing>& foreground,
                                           core::Taste decorum);

// `[此刻状态]`: what `picture_kinds` holds, in words; none when nothing is under way.
std::optional<std::string> picture_state_of(const store::repo::events::CurrentEvents& current,
                                            std::optional<prompt::Doing> starting,
                                            bool romance_compatible);

// An event by its kind and its words, as `core::together_text` gives an action's.
struct NamedEvent {
  core::EventKind kind{};
  std::optional<std::string> words;

  bool operator==(const NamedEvent&) const = default;
};

// Whether the event an accepted together action places is another than the one under way in its
// slot: another kind, or the same with other words. False when nothing is placed.
bool starts_event(const std::optional<NamedEvent>& placed,
                  const std::optional<NamedEvent>& under_way);

// The event `current` holds in the slot `kind` takes, with its words: the row's text, or for a
// `having_sex_together`, read only when `kind` is one too, the act on the user's message that asked
// for it.
boost::asio::awaitable<std::optional<NamedEvent>>
under_way(store::Pool pool, store::repo::events::CurrentEvents current, core::EventKind kind);

// `[对方]`: the user's gender, when one is given and a kind `picture_state_of` names, `starting`
// counted, is one she shares with the user.
std::optional<std::string_view> partner_gender_of(const store::repo::events::CurrentEvents& current,
                                                  std::optional<core::EventKind> starting,
                                                  std::optional<routes::UserGender> gender);

// What she wears for an event: the engine's line, or the outfit she kept into the water with its
// `wear`.
struct WaterDress {
  std::string clothing;
  std::optional<std::string> wear;

  bool operator==(const WaterDress&) const = default;
};

// What the persona wears for the event `foreground`, none when the engine does not dress her for
// it: nothing with a naked `undress`; what she changed into before the user message `placing` that
// placed it, when she keeps that into the water; else `prompt::water_clothing`, her card virginity
// narrowed by her history when that can change the line. `placing` also picks the tier 1 swimsuit;
// without it the coin in `wear` does.
boost::asio::awaitable<std::optional<WaterDress>>
water_clothing_for(store::Pool pool, core::Uuid instance_id,
                   std::optional<core::EventKind> foreground, std::optional<core::Uuid> placing,
                   std::optional<core::Undress> undress, prompt::WaterWear wear);

// `wear`, no virgin's once the instance has had an event of any `EventKind_SEX` kind, or, with
// `by`, one started by that moment.
boost::asio::awaitable<prompt::WaterWear> narrow_virginity(store::Pool pool, core::Uuid instance_id,
                                                           prompt::WaterWear wear,
                                                           std::optional<core::Timestamp> by);

// A foreground kind and when it began.
struct Began {
  core::EventKind kind{};
  core::Timestamp at;
};

// `line`, the engine's clothing for `foreground`, with the coat of a persona who fears the `cold`
// over it: `COAT_LINE` where `prompt::coat_applies`, unless `coat_off` takes it off. Any other line
// is unchanged, without a read.
boost::asio::awaitable<std::optional<std::string>>
coat_over(store::Pool pool, core::Uuid instance_id, std::optional<std::string> line,
          std::optional<Began> foreground, bool cold, core::Timestamp by, bool stripped_now);

// `line`, with `NOTHING_ON` for `COAT_LINE` once she has accepted an `ask_strip` or a `strip`: this
// turn (`stripped_now`), or on a user's message of any of her sessions from `since`, the event's
// start, to `by`. Any other line, and a coat without `since`, is unchanged, without a read.
boost::asio::awaitable<std::optional<std::string>>
coat_off(store::Pool pool, core::Uuid instance_id, std::optional<std::string> line,
         std::optional<core::Timestamp> since, core::Timestamp by, bool stripped_now);

// The user's action on the turn, with its `fkk`.
struct TurnAction {
  std::optional<core::UserAction> action;
  bool fkk = false;
};

// A passion act a 1:1 picture composes from: what the picture shows, and the act's name.
struct PassionScene {
  prompt::Intimacy intimacy;
  std::optional<std::string> name;
};

// The passion act of a picture whose foreground, `placed` counted, is `having_sex_together`; none
// for any other. It is `act`, the turn's action, when this turn places it, else the one on the
// user's message the row points at, else, for her own ask's row, the defaults. An act that remains
// clothed keeps her in what she was shown wearing at the user's message that asked for it, read
// again on every turn of the event: `stored`, her stored outfit, or what that moment's events
// dressed her in, back through three such acts at most. `wear` is the pair, `wear.wearer` the
// persona's side.
boost::asio::awaitable<std::optional<PassionScene>>
passion_scene(store::Pool pool, core::Uuid instance_id, store::repo::events::CurrentEvents current,
              std::optional<core::EventKind> placed, TurnAction act,
              std::optional<routes::UserGender> user_gender, std::optional<turn::Worn> stored,
              prompt::WaterWear wear);

// What her events give a picture, for its `TurnFacts`.
struct PictureState {
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTBEGIN(readability-redundant-member-init)

  // `doing`, `[此刻状态]`.
  std::optional<std::string> state = {};
  // `engine_clothing`.
  std::optional<std::string> clothing_override = {};
  // `inherited`, the `wear` of an outfit she keeps into the water.
  std::optional<std::string> wear = {};
  // `undress`.
  std::optional<core::Undress> undress = {};
  // The foreground the picture reads, a starting one included: what `torn_in_fight` asks for.
  std::optional<core::EventKind> foreground = {};

  // NOLINTEND(readability-redundant-member-init)

  // The picture in a world without clothes: nothing on, nothing kept, nothing undressed.
  [[nodiscard]] PictureState clothes_free() const;

  bool operator==(const PictureState&) const = default;
};

// The state of a group's or an event's picture: the events under way for the instance at
// `at_message`, or at `now` without one, with `starting` in its slot, and what she wears for them
// by `wear`. `period` is her `PersonaTraits::cycle_health`. A `starting` foreground carries no
// `fkk` and was placed by no message. With a failed read of the events `starting` still counts.
boost::asio::awaitable<PictureState>
state_for_picture(store::Pool pool, core::Uuid instance_id, std::optional<core::Uuid> at_message,
                  core::Timestamp now, std::optional<core::EventKind> starting,
                  std::optional<core::Health> period, prompt::WaterWear wear);

} // namespace eros::server::pipeline
