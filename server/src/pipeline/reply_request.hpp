// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `build_reply_request_with` and `build_emotional_reply_request`
// (`pipeline/handlers.rs`) for a 1:1 message: the history, the recalled memories and the rendered
// system prompt of one reply, as the chat request every hop of its chain sends.

#include "app_state.hpp"
#include "error.hpp"
#include "pipeline/turn.hpp"
#include "prompt/prompt.hpp"
#include "prompt/repetition.hpp"

#include "eros/core/tone.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <string>
#include <vector>

namespace eros::server::pipeline {

struct ReplyRequest {
  llm::openrouter::ChatRequest request;
  // The tags of the caller's traits the tier let into the prompt.
  std::vector<std::string> injected_tags;
};

// The system prompt, then `injected`, under the resolved model's parameters. `audit` is the
// caller's provider passthrough; null for a turn that carries none.
llm::openrouter::ChatRequest assemble_chat_request(llm::model_config::ResolvedModel resolved,
                                                   std::string system_prompt,
                                                   std::vector<repetition::Injected> injected,
                                                   const core::LlmAudit* audit);

// Reads what the reply conditions on, anchored at `user_message_id`, and renders it. Only a failed
// read of the session or its history fails; every other read degrades to nothing with a warning.
// `render_reactions` renders `[reactions]`; `carry_outfit` lets an earlier picture's outfit stand
// when the turn has none. `Focused` and `Mean` write that tone's system prompt and read no
// `[emotional_context]`; any other `tone` is the default prompt.
boost::asio::awaitable<std::expected<ReplyRequest, AppError>>
build_reply_request_with(AppState state, core::DecisionInput input, core::ActionPlan plan,
                         core::Uuid session_id, core::Uuid user_id, core::Uuid instance_id,
                         core::Uuid user_message_id, prompt::NowContext now, bool render_reactions,
                         turn::TurnFacts facts, bool carry_outfit,
                         core::Tone tone = core::Tone::Default);

// The least-hint request without its user line: the system prompt alone, from no profile, no
// recalled memory and no embedding call. Of the relationship it shows the latest episodes; `Erotic`
// and `Drowsy` write that tone's prompt, any other `tone` the `emotional` one. It never fails.
boost::asio::awaitable<ReplyRequest>
build_emotional_system_request(AppState state, core::DecisionInput input, core::ActionPlan plan,
                               core::Uuid user_id, core::Uuid instance_id, prompt::NowContext now,
                               turn::TurnFacts facts, core::Tone tone);

// The reply request of a turn on the `emotional` template: the system-only request and the driving
// user message, with no earlier row of the session. Only a failed read of that message fails.
boost::asio::awaitable<std::expected<ReplyRequest, AppError>>
build_emotional_reply_request(AppState state, core::DecisionInput input, core::ActionPlan plan,
                              core::Uuid session_id, core::Uuid user_id, core::Uuid instance_id,
                              core::Uuid user_message_id, prompt::NowContext now,
                              turn::TurnFacts facts, core::Tone tone);

} // namespace eros::server::pipeline
