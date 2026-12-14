// SPDX-License-Identifier: MIT
#pragma once

// Private items of `regex` that its tests call.

#include "eros/llm/regex.hpp"

#include <cstddef>

namespace eros::llm::regex {

// The heap, in bytes, that the `regex` crate 1.13.1 would account for the compiled `hir`: the
// larger of its forward and reverse Thompson NFAs, counted as regex-automata's NFA builder counts
// (`Builder::memory_usage`), which is what `size_limit` bounds. The count stops at the first state
// that takes it past `stop_after` and returns the figure then reached, so a result above
// `stop_after` means "too big" and its value means no more.
std::size_t nfa_memory_usage(const Hir& hir, std::size_t stop_after);

} // namespace eros::llm::regex
