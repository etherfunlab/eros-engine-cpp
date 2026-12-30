// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `prompt.rs`, the prompt of the activity judge, which settles a date in one call: how
// the date moved her, its episode, and the moments of it worth a journal entry.

#include "eros/core/affinity.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace eros::server::prompt {

// The activity judge's static system instruction.
std::string_view activity_judge_system_prompt();

// The data block for the activity judge: her name and the four line axes as bands, the invitation
// as her action line states it, her answer, and the date's transcript, led by a note of the
// `omitted` rows left out when there are any.
std::string activity_judge_user_payload(std::string_view persona_name,
                                        const core::Affinity& affinity, std::string_view invitation,
                                        std::string_view accept_reply, std::string_view transcript,
                                        std::int64_t omitted);

} // namespace eros::server::prompt
