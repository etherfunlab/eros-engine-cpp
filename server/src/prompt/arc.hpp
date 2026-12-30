// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `prompt.rs`, the prompt of the relationship-arc rewrite (`arc_rewrite`).

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::prompt {

// The rewrite's system prompt. The engine guards what comes back, so its length rule is a target,
// not the limit.
std::string_view arc_rewrite_prompt();

// The rewrite's user message: the opening (read-only), the previous arc, and the unfolded episodes
// as `(date range, summary)`, oldest first. Without a previous arc this is the first version, and
// the message says so: that is what asks the model for an opening.
std::string arc_rewrite_user_message(std::optional<std::string_view> opening,
                                     std::optional<std::string_view> previous,
                                     std::span<const std::pair<std::string, std::string>> episodes);

} // namespace eros::server::prompt
