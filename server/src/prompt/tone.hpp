// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `prompt.rs`, the system prompts of the tones other than the default. Each builder
// takes `build_prompt`'s inputs and leaves out of the prompt what its tone withholds, so a caller
// passes the same `PromptInputs` whatever the tone.

#include "prompt/prompt.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/scope.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace eros::server::prompt {

// The one `[this_turn]` line of an `erotic` message, set by the pair's chemistry tier: tier 3 and
// below the first, tier 4 the second, tier 5 the third.
std::string_view erotic_line(std::uint8_t chem_tier);

// The one `[this_turn]` line of a `mean` turn, set by the pair's bond tier: tiers 1 and 2 the
// first, tier 3 the second, tiers 4 and 5 the third.
std::string_view mean_line(std::uint8_t bond_tier);

// The one `[this_turn]` line of a `drowsy` turn, set by the pair's chemistry tier: tiers 1 and 2
// the first, tier 3 the second, tiers 4 and 5 the third.
std::string_view drowsy_line(std::uint8_t chem_tier);

// The `emotional` tone's system prompt: the default prompt with what the engine concludes about
// the user and the relationship left out. Of `in`, `profile_groups`, `relationship_facts`,
// `affinity`, `hints`, `affinity_scope`, `emotional_context`, `nudges` and `anniversaries` are not
// read; `shared_memories` is the block's whole body, and nullopt renders its placeholder.
std::string build_emotional_prompt(const PromptInputs& in);

// The `erotic` tone's system prompt: the `emotional` prompt, plus the `[relationship]` block of
// `affinity` under `affinity_scope` and `erotic_line` of its chemistry tier.
std::string build_erotic_prompt(const PromptInputs& in, const core::Affinity& affinity,
                                core::AffinityScope affinity_scope);

// The `drowsy` tone's system prompt: the `erotic` prompt with `drowsy_line` in place of the erotic
// line.
std::string build_drowsy_prompt(const PromptInputs& in, const core::Affinity& affinity,
                                core::AffinityScope affinity_scope);

// The `focused` tone's system prompt: the default prompt without `[feelings]` and
// `[emotional_context]`, `[reply_length]` at the lowest tier, and `[this_turn]` holding the work
// line alone. Of `in`, `emotional_context` and `nudges` are not read.
std::string build_focused_prompt(const PromptInputs& in);

// The `mean` tone's system prompt: the `focused` prompt with `mean_line` of the bond tier in place
// of the work line; without an affinity, the lowest tier's line.
std::string build_mean_prompt(const PromptInputs& in);

} // namespace eros::server::prompt
