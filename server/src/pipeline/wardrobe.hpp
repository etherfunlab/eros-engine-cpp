// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/wardrobe.rs`: the wardrobe steward (`[tasks.pde_wardrobe]`), whose one
// answer is what she is wearing in the picture about to be drawn; how the picture of an accepted
// `ask_wear` is dressed; and what she keeps on into a wet together event.

#include "app_state.hpp"
#include "prompt/prompt.hpp"

#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/image_events.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::pipeline::turn {
struct TurnFacts;
}

namespace eros::server::pipeline::wardrobe {

// Who dressed her: the values of a picture row's `inputs.clothing_source`. `engine` is both the
// engine's own clothing and an accepted ask's fallback.
inline constexpr std::string_view BY_ENGINE = "engine";
inline constexpr std::string_view BY_PLAN = "plan";
inline constexpr std::string_view BY_STEWARD = "steward";

// How an accepted `ask_wear` dresses its picture.
struct AskedWear {
  // `inputs.wear`: the style's wire name, `none` without one.
  std::string_view wear;
  // The engine's line, over the steward: the swim ladder, the towel, the leaves.
  std::optional<std::string> engine;
  // The body of the steward's `[对方想让她换上]`.
  std::string asked;
  // Her clothing when no steward answers; none for `favorite` and an ask without a style, which
  // leave her to the judge's clothing or the composer.
  std::optional<std::string> fallback;

  bool operator==(const AskedWear&) const = default;
};

// How an accepted `ask_wear` of `style`, with `name` for `custom`, dresses its picture. `last`, her
// last picture or null, is what `topless` goes over.
AskedWear asked_wear(std::optional<core::WearStyle> style, std::optional<std::string_view> name,
                     const prompt::WaterWear& water,
                     const store::repo::image_events::LastWorn* last);

// Her last picture inside `turn::WINDOW_MINUTES` before the turn's moment, read from the picture
// rows. The moment is `driving_message`'s, or `now` when the turn answers no message; with neither
// there is no picture. A failed read is warned and reads as none.
boost::asio::awaitable<std::optional<store::repo::image_events::LastWorn>>
last_worn(store::Pool pool, core::Uuid instance_id, std::optional<core::Uuid> driving_message,
          std::optional<core::Timestamp> now);

// Whether the outfit she changed into is kept into `kind` instead of the engine dressing her for
// it: every wet kind outside the naturism group, and sunbathing.
bool keeps_into_the_water(core::EventKind kind);

// What she changed into before the wet event `kind` that the user message `placing` placed, and
// keeps through it: her last picture before that message, when its `wear` is a style kept into
// `kind` and its clothing is not empty. No read for a kind she keeps nothing into.
boost::asio::awaitable<std::optional<store::repo::image_events::LastWorn>>
inherited(store::Pool pool, core::Uuid instance_id, core::EventKind kind, core::Uuid placing);

// What the steward reads beside the persona. Without `asked`, or with a blank `current_state`,
// `place` or `last_place`, that section is dropped; every other empty one is written as `（无）`.
struct StewardAsk {
  // Her last outfit, null without one.
  const store::repo::image_events::LastWorn* worn = nullptr;
  // `[对方想让她换上]`: the accepted ask's `asked`.
  std::optional<std::string_view> asked = std::nullopt;
  // `[此刻状态]`, `[此刻所在]`, `[刚才所在]`.
  std::optional<std::string_view> current_state = std::nullopt;
  std::optional<std::string_view> place = std::nullopt;
  std::optional<std::string_view> last_place = std::nullopt;
  const prompt::NowContext& now;
  std::string_view recent_scene;
  std::string_view latest_user_msg;
};

// The steward's user message: `[label]`, a newline and the body for each section.
std::string steward_payload(const core::CompanionPersona& persona, const StewardAsk& ask);

// The `inputs.wardrobe` audit object: `status`, `generation_id` when an attempt answered, and the
// sections of the payload the picture's row does not already hold.
core::Value steward_audit(const core::CompanionPersona& persona, const StewardAsk& ask,
                          std::string_view status, const std::optional<std::string>& generation_id);

// What `dress` concluded: her clothing, none when no model answered; the audit object; and the
// failed attempts under the task `pde_wardrobe`.
struct Dressed {
  std::optional<std::string> clothing;
  core::Value audit;
  std::vector<llm::failure::AttemptFailure> failures;
};

// Asks the steward what she is wearing, one attempt per model, each within `FILTER_TIMEOUT`. A
// transport error or a timeout is a failure and moves on; an empty answer moves on. Never fails.
// `recent_scene` is the caller's `facts.picture_scene`. Runs on a strand.
boost::asio::awaitable<Dressed> dress(AppState state, llm::model_config::ResolvedWardrobe config,
                                      core::CompanionPersona persona, core::Uuid session_id,
                                      turn::TurnFacts facts, std::string recent_scene);

} // namespace eros::server::pipeline::wardrobe
