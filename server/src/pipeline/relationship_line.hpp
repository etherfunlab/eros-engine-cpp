// SPDX-License-Identifier: MIT
#pragma once

// The sentence that tells a spoken reply how the two stand (`relationship_line`,
// `pipeline/voice.rs`). Voice and speech markup share it.

#include "eros/core/affinity.hpp"
#include "eros/core/scope.hpp"

#include <optional>
#include <string>

namespace eros::server::pipeline {

// The tone of the bond's tier, then of the chemistry's, each only when `scope` has an axis of that
// line; none when it has neither. Read off `affinity` each time, as no turn that speaks grades it.
std::optional<std::string> relationship_line(const core::Affinity& affinity,
                                             core::AffinityScope scope);

} // namespace eros::server::pipeline
