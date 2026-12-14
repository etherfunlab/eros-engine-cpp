// SPDX-License-Identifier: MIT
#pragma once

// Bring-your-own-key transport: the audit label, and the analysis of an end user's regex rules.

#include "eros/llm/regex.hpp"

#include <cstddef>
#include <expected>
#include <string_view>

namespace eros::llm::byok {

// The provider label every BYOK hop is recorded under, whatever name the end user gave their
// provider (spec §8.1).
inline constexpr std::string_view AUDIT_LABEL = "byok";

// Compiled-size cap for an end user's `output_regex` pattern, applied to both the NFA and the lazy
// DFA (spec §4.2).
inline constexpr std::size_t REGEX_SIZE_LIMIT = std::size_t{1} << 20U;

// Compiles an end user's `output_regex` pattern under `REGEX_SIZE_LIMIT`. A syntax error and a
// construct outside the regular-expression subset come back as `regex::parse` gives them; a
// pattern the regex crate might refuse as too big is `Refused` (see `Regex::compile`).
std::expected<regex::Regex, regex::Error> compile_pattern(std::string_view pattern);

// True when a strip rule `pattern` → `replacement` can never lengthen the text it rewrites (spec
// §4.2). Rules run in sequence on each other's output, so a growing rule would compound.
// `replacement` must hold no `$` (nothing expands per match) and be no longer in bytes than the
// shortest text `pattern` can match: a pattern that can match the empty string admits only the
// empty replacement, and one that can match nothing admits any. A pattern that does not parse, or
// lies outside the regular-expression subset, admits none.
bool replacement_is_non_growing(std::string_view pattern, std::string_view replacement);

} // namespace eros::llm::byok
