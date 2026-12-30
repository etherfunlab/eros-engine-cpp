// SPDX-License-Identifier: MIT
#pragma once

// Upstream's "state in pictures" (`pipeline/stream.rs`): what her events say of her in a picture,
// how far they undress her, and the `[此刻状态]` the picture composer, the scene director and the
// scene secretary read.

#include "prompt/prompt.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/store/repo/events.hpp"

#include <optional>
#include <string>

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

} // namespace eros::server::pipeline
