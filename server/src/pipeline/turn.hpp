// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/turn.rs`: the facts of one turn, which the reply prompt renders from, and
// the picture the user sent as a prompt reads it. `TurnFacts` holds what a turn without a user
// action, a date, a scene director or a wardrobe steward settles.

#include "prompt/prompt.hpp"

#include "eros/core/json.hpp"
#include "eros/core/types.hpp"
#include "eros/store/repo/scene_state.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eros::server::pipeline::turn {

// How long after a write a stored outfit counts for the reply that carries it.
inline constexpr std::int32_t WINDOW_MINUTES = 45;

// Whether a value written `seconds_ago` seconds before the turn's moment is inside the window.
bool within_window(std::int64_t seconds_ago);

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

struct TurnFacts {
  // What the scene state held before the turn.
  store::repo::scene_state::SceneBefore before;
  // The reply's lines of her events: under way and just now.
  prompt::EventLines event_lines;
  std::optional<std::string> body_state;
  // The engine's own clothing line.
  std::optional<std::string> engine_clothing;
  // The picture the user sent.
  std::optional<UserImage> user_image;

  // The outfit a reply carries: the stored one inside the window, with `wear` or, while the
  // steward is on, dressed by it, and not empty.
  [[nodiscard]] std::optional<std::string> carried_outfit(bool steward_on) const;

  // The reply's outfit line: the engine's clothing, else the plan's, a blank one writing no line;
  // with neither, `carried`.
  [[nodiscard]] std::optional<std::string> reply_outfit(const core::ActionPlan& plan,
                                                        std::optional<std::string> carried) const;
};

} // namespace eros::server::pipeline::turn
