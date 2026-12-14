// SPDX-License-Identifier: MIT
#pragma once

// Private items of `stream_scrub` that its tests call.

#include "eros/llm/regex.hpp"

#include <cstddef>
#include <optional>

namespace eros::llm::stream_scrub {

// Max match length (bytes) after which a `^`-anchored rule's matchability is fully decided,
// computed by stripping TRAILING nullable elements (e.g. a trailing `\s*`) from the top-level
// concat and taking the remainder's `maximum_len`. Rationale: the stripped tail matches empty, so
// a match exists iff the bounded "core" matches — and an anchored core match lies entirely within
// the first `bound` bytes. `nullopt` = matchability can stay open-ended (e.g. an inner unbounded
// class); the transform then holds until a match completes or end-of-stream.
std::optional<std::size_t> head_decision_bound(const regex::Hir& hir);

} // namespace eros::llm::stream_scrub
