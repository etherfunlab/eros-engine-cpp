// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `memory_hygiene.rs`: recall-time dedup of companion memories. A recalled item whose
// normalised form equals one already kept is dropped; a fact present in both the profile and the
// relationship layer is kept in the profile. Pure.

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::memory_hygiene {

using ProfileGroups = std::vector<std::pair<std::string, std::vector<std::string>>>;

// `char::to_lowercase` of one code point, as UTF-8.
std::string to_lowercase(char32_t c);

// A memory or turn line as compared: a leading `用户：` or `AI：` label stripped, white space runs
// collapsed to one space, trimmed, and every character lowercased.
std::string normalize(std::string_view s);

// Dedup recalled memories before they enter the prompt, profile groups first. Order-preserving.
std::pair<ProfileGroups, std::vector<std::string>>
prune_recalled(ProfileGroups profile_groups, std::vector<std::string> relationship_facts);

} // namespace eros::server::memory_hygiene
