// SPDX-License-Identifier: MIT
#include "pipeline/turn.hpp"

#include "pipeline/handlers.hpp"

#include "eros/core/text.hpp"
#include "eros/core/types.hpp"

#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::pipeline::turn {

namespace {

// The preamble of a picture the vision run could not read.
constexpr std::string_view UNDESCRIBED = "[用户发送了一张图片，但内容无法识别]";
// The body a picture-only line carries in place of the user's text.
constexpr std::string_view NO_TEXT = "[用户未附文字]";
// `scene_state.outfit_source` of an outfit the wardrobe steward chose.
constexpr std::string_view BY_STEWARD = "steward";

} // namespace

bool within_window(std::int64_t seconds_ago) {
  return seconds_ago <= std::int64_t{WINDOW_MINUTES} * 60;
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
  return std::format("{}\n\n{}", image->preamble(), core::trim(text).empty() ? NO_TEXT : text);
}

std::optional<std::string> TurnFacts::carried_outfit(bool steward_on) const {
  if (!before.outfit || !within_window(before.outfit->seconds_ago)) {
    return std::nullopt;
  }
  const auto& outfit = *before.outfit;
  if ((outfit.wear || (steward_on && outfit.source == BY_STEWARD)) && !outfit.clothing.empty()) {
    return outfit.clothing;
  }
  return std::nullopt;
}

std::optional<std::string> TurnFacts::reply_outfit(const core::ActionPlan& plan,
                                                   std::optional<std::string> carried) const {
  const std::optional<std::string>& worn = engine_clothing ? engine_clothing : plan.clothing;
  if (!worn) {
    return carried;
  }
  if (core::trim(*worn).empty()) {
    return std::nullopt;
  }
  return worn;
}

} // namespace eros::server::pipeline::turn
