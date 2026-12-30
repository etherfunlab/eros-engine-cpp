// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `repetition.rs`: anti-repetition on what the model conditions on. The strips transform
// one injected history row, never the stored one; `cancel_echo` drops duplicated rows from a turn's
// window. Pure.

#include "prompt/history_window.hpp"

#include "eros/core/uuid.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::repetition {

using history_window::Injected;

// A turn without its leading sentence: everything up to and including the end mark of the first
// segment that is not blank, the rest trimmed. Empty when there is no second sentence.
std::string strip_leading_sentence(std::string_view text);

// A row without its parenthesised action blocks (`[(（][^)）]{1,120}[)）]`), white space runs
// collapsed in each line and empty lines dropped.
std::string strip_action_blocks(std::string_view text);

// What one turn's echo cancellation removed; all zero when the window held no duplicate.
struct EchoStats {
  std::size_t dropped = 0;
  std::size_t kept = 0;
  // Distinct texts that occurred more than once, and the largest occurrence count among them.
  std::size_t groups = 0;
  std::size_t max_occ = 0;

  bool operator==(const EchoStats&) const = default;
};

// `msgs` without every row whose text, not blank, occurs more than once, whatever its role, the row
// `current_id` kept. Order-preserving.
std::pair<std::vector<Injected>, EchoStats> cancel_echo(std::vector<Injected> msgs,
                                                        const core::Uuid& current_id);

} // namespace eros::server::repetition
