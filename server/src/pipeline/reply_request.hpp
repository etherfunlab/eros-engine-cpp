// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `build_reply_request_with` (`pipeline/handlers.rs`) for a 1:1 turn in the default
// tone: the history, the recalled memories and the rendered system prompt of one reply, as the
// chat request every hop of its chain sends.

#include "app_state.hpp"
#include "error.hpp"
#include "pipeline/turn.hpp"
#include "prompt/prompt.hpp"
#include "prompt/repetition.hpp"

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
// when the turn has none.
boost::asio::awaitable<std::expected<ReplyRequest, AppError>>
build_reply_request_with(AppState state, core::DecisionInput input, core::ActionPlan plan,
                         core::Uuid session_id, core::Uuid user_id, core::Uuid instance_id,
                         core::Uuid user_message_id, prompt::NowContext now, bool render_reactions,
                         turn::TurnFacts facts, bool carry_outfit);

} // namespace eros::server::pipeline
