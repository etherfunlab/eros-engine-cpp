// SPDX-License-Identifier: MIT
#include "pipeline/turn.hpp"

#include "pipeline/handlers.hpp"
#include "pipeline/wardrobe.hpp"
#include "prompt/action.hpp"
#include "prompt/clothing.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/store/repo/image_events.hpp"
#include "eros/store/repo/scene_state.hpp"

#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::pipeline::turn {

namespace {

using store::repo::image_events::LastWorn;
using store::repo::scene_state::SceneBefore;
using store::repo::scene_state::StoredOutfit;

// The preamble of a picture the vision run could not read.
constexpr std::string_view UNDESCRIBED = "[用户发送了一张图片，但内容无法识别]";
// The body a picture-only line carries in place of the user's text.
constexpr std::string_view NO_TEXT = "[用户未附文字]";
// What `[此刻状态]` says of her on a turn that accepts an `ask_wear`.
constexpr std::string_view CHANGED = "刚换上对方想看的这一身，正在给对方看";
// What a fight adds after her line, and what it says when she has none.
constexpr std::string_view TORN = "，在战斗中被撕破了大半";
constexpr std::string_view TORN_CLOTHES = "衣服在战斗中被撕破了大半";

bool blank(std::string_view text) { return core::trim(text).empty(); }

const StoredOutfit* outfit_in_window(const SceneBefore& before) {
  return before.outfit && within_window(before.outfit->seconds_ago) ? &*before.outfit : nullptr;
}

LastWorn last_worn_of(const StoredOutfit& outfit) {
  return {
      .clothing = outfit.clothing,
      .source = outfit.source,
      .wear = outfit.wear,
      .minutes = static_cast<std::int32_t>(outfit.seconds_ago / 60),
  };
}

// The stored outfit an accepted accessory goes over; null without one.
const StoredOutfit* accessory_outfit(const TurnFacts& facts) {
  if (!facts.accessory || facts.engine_clothing) {
    return nullptr;
  }
  const StoredOutfit* const stored = outfit_in_window(facts.before);
  return stored != nullptr && !blank(stored->clothing) ? stored : nullptr;
}

std::string_view dressed_by(const StoredOutfit& outfit) {
  if (outfit.source == wardrobe::BY_PLAN) {
    return wardrobe::BY_PLAN;
  }
  return outfit.source == wardrobe::BY_STEWARD ? wardrobe::BY_STEWARD : wardrobe::BY_ENGINE;
}

} // namespace

bool within_window(std::int64_t seconds_ago) {
  return seconds_ago <= std::int64_t{WINDOW_MINUTES} * 60;
}

std::optional<std::string> Worn::at(core::Timestamp moment) const {
  // `within_window` of the whole seconds between the two.
  if (moment - written >= core::Duration::seconds((std::int64_t{WINDOW_MINUTES} * 60) + 1)) {
    return std::nullopt;
  }
  return clothing;
}

std::optional<Worn> stored_outfit(const SceneBefore& before, core::Timestamp moment) {
  if (!before.outfit) {
    return std::nullopt;
  }
  const std::string_view clothing = core::trim(before.outfit->clothing);
  if (clothing.empty()) {
    return std::nullopt;
  }
  return Worn{
      .clothing = std::string(clothing),
      .written = moment - core::Duration::seconds(before.outfit->seconds_ago),
  };
}

std::string UserImage::preamble() const {
  if (described) {
    if (auto preamble = handlers::build_image_preamble(*described)) {
      return std::move(*preamble);
    }
  }
  return std::string{UNDESCRIBED};
}

std::string with_image(const UserImage* image, std::string_view text) {
  if (image == nullptr) {
    return std::string{text};
  }
  return std::format("{}\n\n{}", image->preamble(), blank(text) ? NO_TEXT : text);
}

bool torn_in_fight(const core::Worlds& worlds, std::optional<core::EventKind> foreground) {
  return worlds.contains(core::Setting::BattleMaidens) && worlds.has_clothes() &&
         (foreground == core::EventKind::FightingTogether ||
          foreground == core::EventKind::SparringTogether);
}

std::optional<Outfit> TurnFacts::worn(const core::ActionPlan& plan,
                                      std::optional<std::string_view> steward) const {
  if (engine_clothing) {
    return Outfit{.clothing = *engine_clothing, .by = wardrobe::BY_ENGINE};
  }
  if (const StoredOutfit* const stored = accessory_outfit(*this)) {
    return Outfit{.clothing = stored->clothing, .by = dressed_by(*stored)};
  }
  if (plan.clothing) {
    return Outfit{.clothing = *plan.clothing, .by = wardrobe::BY_PLAN};
  }
  if (steward) {
    return Outfit{.clothing = std::string(*steward), .by = wardrobe::BY_STEWARD};
  }
  if (asked && asked->fallback) {
    return Outfit{.clothing = *asked->fallback, .by = wardrobe::BY_ENGINE};
  }
  return std::nullopt;
}

std::optional<Outfit> TurnFacts::dressed(const core::ActionPlan& plan,
                                         std::optional<std::string_view> steward) const {
  auto outfit = worn(plan, steward);
  if (outfit && accessory && !blank(outfit->clothing)) {
    const std::string_view phrase = core::worn(*accessory);
    if (!outfit->clothing.contains(phrase)) {
      outfit->clothing += std::format("，{}", phrase);
    }
  }
  return outfit;
}

std::optional<LastWorn> TurnFacts::accessory_base() const {
  const StoredOutfit* const stored = accessory_outfit(*this);
  return stored == nullptr ? std::nullopt : std::optional{last_worn_of(*stored)};
}

bool TurnFacts::needs_steward(const core::ActionPlan& plan) const {
  return !engine_clothing && accessory_outfit(*this) == nullptr && !plan.clothing;
}

std::optional<std::string> TurnFacts::reply_outfit(const core::ActionPlan& plan,
                                                   std::optional<std::string> carried) const {
  std::optional<std::string> line;
  if (auto outfit = dressed(plan, std::nullopt)) {
    if (!blank(outfit->clothing)) {
      line = std::move(outfit->clothing);
    }
  } else if (!asked) {
    line = std::move(carried);
  }
  return shown_clothing(line);
}

std::optional<std::string> TurnFacts::shown_clothing(std::optional<std::string_view> line) const {
  std::optional<std::string> shown;
  if (undress == core::Undress::Half) {
    shown = prompt::half_over(line);
  } else if (line) {
    shown = std::string(*line);
  }
  if (!torn || (shown && prompt::is_naked_line(*shown))) {
    return shown;
  }
  if (!shown || blank(*shown)) {
    return std::string(TORN_CLOTHES);
  }
  *shown += TORN;
  return shown;
}

std::optional<std::string> TurnFacts::carried_place() const {
  if (!before.place || !within_window(before.place->seconds_ago)) {
    return std::nullopt;
  }
  return before.place->place;
}

std::optional<LastWorn> TurnFacts::last_worn() const {
  const StoredOutfit* const outfit = outfit_in_window(before);
  return outfit == nullptr ? std::nullopt : std::optional{last_worn_of(*outfit)};
}

std::optional<std::string> TurnFacts::carried_outfit(bool steward_on) const {
  const StoredOutfit* const outfit = outfit_in_window(before);
  if (outfit == nullptr || outfit->clothing.empty()) {
    return std::nullopt;
  }
  if (!outfit->wear && !(steward_on && outfit->source == wardrobe::BY_STEWARD)) {
    return std::nullopt;
  }
  return outfit->clothing;
}

std::optional<std::string> TurnFacts::picture_state() const {
  if (!asked && !accessory) {
    return doing;
  }
  const std::string changed = asked ? std::string(CHANGED)
                                    : std::format("刚{}对方想看的{}，正在给对方看",
                                                  core::verb(*accessory), core::zh(*accessory));
  return doing ? std::format("{}；{}", *doing, changed) : changed;
}

std::string_view TurnFacts::picture_scene(std::string_view scene) const {
  return asked ? std::string_view{} : scene;
}

std::optional<std::string> TurnFacts::picture_last_scene() const {
  return starts_event ? std::nullopt : event_lines.last_scene;
}

std::string TurnFacts::user_line() const {
  return with_image(user_image ? &*user_image : nullptr,
                    prompt::composer_user_text(action ? &*action : nullptr, action_undress,
                                               action_response, user_text));
}

} // namespace eros::server::pipeline::turn
