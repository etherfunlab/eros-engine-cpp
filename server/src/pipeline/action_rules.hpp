// SPDX-License-Identifier: MIT
#pragma once

// Upstream's rules of a user action's turn (`pipeline/stream.rs`): which answers are settled
// whatever the judge says, which turns show her picture, and what an accept leaves behind.

#include "eros/core/events_fwd.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"

#include <optional>
#include <string>

namespace eros::server::pipeline {

// `is_picture_action`: whether an accepted `action` shows her picture: a photo, a strip, a dance or
// an outfit asked for, or anything done together.
bool is_picture_action(const core::UserAction& action);

// `picture_action`: the action type the plan of a picture action's turn, or of a date's, changes
// to; none when it stands. An accepted picture action with an image executor is words and a
// picture of her face; every other of these turns is words only.
std::optional<core::ActionType> picture_action(const core::Event& event,
                                               const core::ActionPlan& plan,
                                               bool image_executor_available);

// `apply_forced_refusal` and `apply_forced_accept`: an action a rule `refused` or `accepted` before
// the judge has that answer, whatever the plan settled on. A plan without an answer keeps none.
void apply_forced_refusal(core::ActionPlan& plan, bool refused);
void apply_forced_accept(core::ActionPlan& plan, bool accepted);

// `taken_on_accept`: what she takes on an accepted turn: the item of a `give` or of a habit action.
std::optional<core::GivenItem> taken_on_accept(const core::Event& event,
                                               std::optional<core::ActionResponse> response);

// `accepted_together`: the event an accepted together action puts her in.
std::optional<core::EventKind> accepted_together(const std::optional<core::UserAction>& action,
                                                 std::optional<core::ActionResponse> response);

// `action_text`: the action as the judge and the scene director read it, with what each answer to
// it means, and its outcome when a rule `decided` it before the judge; none on a turn without one.
std::optional<std::string> action_text(const core::DecisionInput& input,
                                       std::optional<core::ActionResponse> decided);

} // namespace eros::server::pipeline
