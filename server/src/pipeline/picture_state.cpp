// SPDX-License-Identifier: MIT
#include "pipeline/picture_state.hpp"

#include "prompt/prompt.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/store/repo/events.hpp"

#include <optional>
#include <string>

namespace eros::server::pipeline {

using store::repo::events::CurrentEvents;

PictureKinds picture_kinds(const CurrentEvents& current, std::optional<prompt::Doing> starting,
                           bool romance_compatible) {
  PictureKinds out;
  if (current.background) {
    out.background = current.background->kind;
  }
  if (current.cycle) {
    out.cycle = current.cycle->kind;
  }
  if (current.foreground) {
    const auto& event = *current.foreground;
    out.foreground = prompt::Doing{
        .kind = event.kind,
        .text = event.text,
        .undress = core::undressed_by_fkk(event.kind, event.fkk, romance_compatible),
    };
  }
  if (starting) {
    switch (core::slot(starting->kind)) {
    case core::Slot::Background:
      out.background = starting->kind;
      break;
    case core::Slot::Cycle:
      out.cycle = starting->kind;
      break;
    case core::Slot::Foreground:
      out.foreground = starting;
      break;
    }
  }
  return out;
}

std::optional<core::Undress> foreground_undress(const CurrentEvents& current,
                                                bool romance_compatible, core::Taste decorum) {
  return shown_undress(picture_kinds(current, std::nullopt, romance_compatible).foreground,
                       decorum);
}

std::optional<core::Undress> shown_undress(const std::optional<prompt::Doing>& foreground,
                                           core::Taste decorum) {
  if (!foreground) {
    return std::nullopt;
  }
  return foreground->undress ? foreground->undress
                             : core::dressing_undress(foreground->kind, decorum);
}

std::optional<std::string> picture_state_of(const CurrentEvents& current,
                                            std::optional<prompt::Doing> starting,
                                            bool romance_compatible) {
  const PictureKinds kinds = picture_kinds(current, starting, romance_compatible);
  return prompt::current_state(kinds.background, kinds.cycle, kinds.foreground);
}

} // namespace eros::server::pipeline
