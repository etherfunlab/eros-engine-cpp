// SPDX-License-Identifier: MIT
#pragma once

// What `affinity` and `relationship` need of each other: `Affinity` is declared here and defined in
// affinity.hpp, which includes relationship.hpp; relationship.hpp reads it through this header.

#include "eros/core/json.hpp"

#include <cstdint>
#include <string_view>

namespace eros::core {

struct Affinity;

// The two relationship lines: Bond = trust + intrigue (friendship), Chemistry = intimacy + tension
// (romance). Names the line a user action touches (spec 2026-10-05-chat-user-actions-design.md
// §4.1).
enum class AffinityLine : std::uint8_t { Bond, Chemistry };

std::string_view as_str(AffinityLine self);

// The lowest score the line and each of its two axes can take.
double floor(AffinityLine self);

// The line's lowest signed tier: -3 for bond, -2 for chemistry.
std::int8_t bottom_tier(AffinityLine self);

void to_json(Json& j, AffinityLine value);
void from_json(const Json& j, AffinityLine& value);

} // namespace eros::core
