// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/turn.rs`: the facts of one turn, settled once the judge has ruled and the
// scene director has answered, which the reply prompt and the picture composer both render from.
// They stand beside the judge's `ActionPlan` and never replace it.

#include "pipeline/wardrobe.hpp"
#include "prompt/prompt.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/image_events.hpp"
#include "eros/store/repo/scene_state.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eros::server::pipeline::turn {

// How long after a write a stored place or outfit counts for the prompts that read it.
inline constexpr std::int32_t WINDOW_MINUTES = 45;

// Whether a value written `seconds_ago` seconds before the turn's moment is inside the window.
bool within_window(std::int64_t seconds_ago);

// Her stored outfit as a passion act that keeps clothes on reads it: what she had on when no event
// dressed her, and when that was written.
struct Worn {
  std::string clothing;
  core::Timestamp written;

  // The clothing, when it was inside the window at `moment`; one written after it counts.
  [[nodiscard]] std::optional<std::string> at(core::Timestamp moment) const;

  bool operator==(const Worn&) const = default;
};

// Her stored outfit when it is not blank, whoever dressed her. `moment` is the turn's, the one
// `before` was read at.
std::optional<Worn> stored_outfit(const store::repo::scene_state::SceneBefore& before,
                                  core::Timestamp moment);

// What the turn knows of the picture the user sent: the stored `metadata.vision` of a described
// one, or none for one the vision run could not describe.
struct UserImage {
  std::optional<core::Value> described;

  // The preamble the reply model reads for it.
  [[nodiscard]] std::string preamble() const;

  bool operator==(const UserImage&) const = default;
};

// `text` with the picture's preamble and a blank line in front, a blank text as the "no text"
// marker; unchanged without a picture.
std::string with_image(const UserImage* image, std::string_view text);

// Whether a fight tears her clothes this turn: the battle maidens' world is among hers, none of
// hers is without clothes, and `foreground`, under way or starting, is a fight or a spar.
bool torn_in_fight(const core::Worlds& worlds, std::optional<core::EventKind> foreground);

// What she has on and who dressed her: `wardrobe::BY_ENGINE`, `BY_PLAN` or `BY_STEWARD`.
struct Outfit {
  std::string clothing;
  std::string_view by;

  bool operator==(const Outfit&) const = default;
};

struct TurnFacts {
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTBEGIN(readability-redundant-member-init)

  // The turn's `[now]` context.
  prompt::NowContext now = {};
  // The user message the turn answers; none for a turn that answers none.
  std::optional<core::Uuid> driving_message = {};
  // The instance's own 1:1 session when the picture is recorded under another, a group's: the
  // session the scene state's writes check.
  std::optional<core::Uuid> home_session = {};
  // What the scene state held before the turn.
  store::repo::scene_state::SceneBefore before = {};
  // The reply's lines of her events, and the turn's places: `scene`, where the scene director put
  // her, and `last_scene`, the place carried from before when it gave none.
  prompt::EventLines event_lines = {};
  // Whether the turn starts a together event, set while the scene director is on: the place it
  // carries is then from before the action.
  bool starts_event = false;
  // The composer's `[此刻状态]`: what she is doing, an accepted together action included.
  std::optional<std::string> doing = {};
  // Her body state, read by the reply and the composer.
  std::optional<std::string> body_state = {};
  // Her needs, read by the reply.
  std::optional<std::string> needs = {};
  // The partner's gender, read by the composer.
  std::optional<std::string_view> partner_gender = {};
  // The picture's passion section.
  std::optional<std::string> intimacy = {};
  // The engine's own clothing line.
  std::optional<std::string> engine_clothing = {};
  // The `wear` of the outfit she keeps into the water, the picture row's `inputs.wear` when no ask
  // sets it.
  std::optional<std::string> inherited = {};
  // The accepted `ask_wear`.
  std::optional<wardrobe::AskedWear> asked = {};
  // The accepted `ask_wear_accessory`'s accessory.
  std::optional<core::Accessory> accessory = {};
  // The user's text as the reply model reads it.
  std::string user_text = {};
  // The picture the user sent.
  std::optional<UserImage> user_image = {};
  // The user's action of the turn, how far his `fkk` on it undresses the pair, and her answer.
  std::optional<core::UserAction> action = {};
  std::optional<core::Undress> action_undress = {};
  std::optional<core::ActionResponse> action_response = {};
  // How far she is undressed this turn: by the foreground under way, by an accepted `ask_wear`'s
  // own `fkk` on a turn it dresses, and not at all on a turn a passion act dresses. It shows over
  // her clothing (`shown_clothing`); the scene state keeps the clothing itself.
  std::optional<core::Undress> undress = {};
  // `torn_in_fight`: shown over her clothing as `undress` is.
  bool torn = false;

  // NOLINTEND(readability-redundant-member-init)

  // What she has on in this turn, the first source that has a value: the engine's clothing, on an
  // accepted accessory her stored outfit, the plan's, the steward's answer when one is given, an
  // accepted `ask_wear`'s words. A value that is blank wins all the same.
  [[nodiscard]] std::optional<Outfit> worn(const core::ActionPlan& plan,
                                           std::optional<std::string_view> steward) const;

  // `worn` with the accepted accessory's phrase after a line that is neither blank nor has it.
  [[nodiscard]] std::optional<Outfit> dressed(const core::ActionPlan& plan,
                                              std::optional<std::string_view> steward) const;

  // The stored outfit an accepted accessory goes over, as the picture's record reads it: inside the
  // window and not blank, when the engine does not dress her.
  [[nodiscard]] std::optional<store::repo::image_events::LastWorn> accessory_base() const;

  // Whether the steward is asked: neither the engine, the outfit an accessory goes over nor the
  // plan dresses her.
  [[nodiscard]] bool needs_steward(const core::ActionPlan& plan) const;

  // The reply's outfit line: `dressed` without a steward, a blank one writing no line; with none,
  // `carried`, but not on a turn with an accepted `ask_wear`. Shown through `shown_clothing`.
  [[nodiscard]] std::optional<std::string> reply_outfit(const core::ActionPlan& plan,
                                                        std::optional<std::string> carried) const;

  // What she is shown wearing for `line`, her clothing this turn: half undone with a half undress,
  // then torn on a torn turn, a naked line left as it is.
  [[nodiscard]] std::optional<std::string>
  shown_clothing(std::optional<std::string_view> line) const;

  // The stored place inside the window: the `last_scene` of a turn without a scene.
  [[nodiscard]] std::optional<std::string> carried_place() const;

  // The stored outfit inside the window, whoever dressed her: the steward's `[上次穿着]`.
  [[nodiscard]] std::optional<store::repo::image_events::LastWorn> last_worn() const;

  // The outfit a reply carries: the stored one inside the window, with `wear` or, while the
  // steward is on, dressed by it, and not empty.
  [[nodiscard]] std::optional<std::string> carried_outfit(bool steward_on) const;

  // `[此刻状态]` as the composer and the steward read it: `doing`, then the change of clothes or
  // the accessory she accepted this turn.
  [[nodiscard]] std::optional<std::string> picture_state() const;

  // `[最近场景]` as the composer and the steward read it: `scene`, and nothing on a turn that
  // accepts an `ask_wear`, which all of it predates. A view of `scene`.
  [[nodiscard]] std::string_view picture_scene(std::string_view scene) const;

  // `[刚才所在]` as the composer and the steward read it: the carried place, and nothing on a turn
  // that starts a together event.
  [[nodiscard]] std::optional<std::string> picture_last_scene() const;

  // The user's line as the composer and the steward read it: the action's marker, the text and the
  // outcome, with the sent picture's preamble in front.
  [[nodiscard]] std::string user_line() const;
};

} // namespace eros::server::pipeline::turn
