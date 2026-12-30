// SPDX-License-Identifier: MIT
#pragma once

// Upstream's judge of a chat turn (`pipeline/stream.rs`): what it is asked, how its verdict is
// read, what the engine lets it do, and the text its audit row keeps.

#include "app_state.hpp"
#include "pipeline/reasoning_call.hpp"
#include "pipeline/transcript.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline {

// What the judge may propose.
enum class PdeAction : std::uint8_t { ReplyText, Ghost, ReplyImage, ReplyTextImage, ProductQa };

std::string_view as_str(PdeAction self);

// The needs as the judge rated them. `outing` and `indulgence` may be left out.
struct VerdictNeeds {
  core::NeedLevel social{};
  core::NeedLevel emotional{};
  std::optional<core::NeedLevel> outing;
  std::optional<core::NeedLevel> indulgence;

  // The levels in effect: one the judge left out keeps the level it was `shown`, `mid` when it was
  // shown none.
  [[nodiscard]] core::Needs resolve(const std::optional<core::Needs>& shown) const;

  bool operator==(const VerdictNeeds&) const = default;
};

// The judge's verdict. `inner_state` and `clothing` are its own prose: `sanitize_inner_state`
// makes them fit for a prompt. `reason` is never shown to a model.
struct PdeVerdict {
  PdeAction action{};
  std::string inner_state;
  // None leaves the turn's cadence to the dice.
  std::optional<core::ReplyMode> reply_mode;
  std::optional<std::string> reason;
  core::ImageRef image_ref{};
  std::optional<std::string> aspect_ratio;
  std::optional<std::string> clothing;
  // Its answer to the turn's action; none reads as an accept.
  std::optional<core::ActionResponse> action_response;
  std::optional<VerdictNeeds> needs;

  bool operator==(const PdeVerdict&) const = default;
};

// `parse_pde_verdict`: the verdict in a model's answer. Only `action` is required; needs of a wrong
// shape read as none, any other field of a wrong type refuses the whole verdict.
std::optional<PdeVerdict> parse_pde_verdict(std::string_view text);

using PdeDecisionRun = JudgeRun<PdeVerdict>;

// `pde_response_format`: OpenRouter's strict `response_format` for the verdict.
core::Value pde_response_format();

// `run_pde_decision`: asks the judge of `[tasks.pde_decision]` about `ctx`, each model of its chain
// for at most `pde.timeout`. Any status but `Ok` leaves the turn to the rules. Runs on a strand.
boost::asio::awaitable<PdeDecisionRun> run_pde_decision(AppState state, core::Uuid session_id,
                                                        llm::model_config::ResolvedPde pde,
                                                        std::string ctx,
                                                        ReasoningSink on_reasoning);

// `image_capability_available`: whether this turn can show a picture: the caller takes one, and
// `[tasks.chat_image_prompt_compose]` is configured to write its prompt. It asks only whether the
// task is there: resolving it would move its round-robin on.
bool image_capability_available(bool executor_available,
                                const llm::model_config::ModelConfig& model_config);

// `guard_action`: what the turn does with the judge's proposal. A silence the hard protections
// refuse, a picture or a product answer the turn cannot give, and on an `action_turn` anything out
// of character, become a text reply.
core::ActionType guard_action(PdeAction proposed, const core::Affinity& affinity,
                              const core::ConversationSignals& signals,
                              bool image_executor_available, bool product_qa_available,
                              bool action_turn);

// `apply_ghosting_killswitch`: with ghosting off, a silence becomes a text reply that carries
// `hints`.
core::ActionPlan apply_ghosting_killswitch(core::ActionPlan plan, bool ghosting_enabled,
                                           const core::DecisionInput& input,
                                           std::vector<std::string> hints);

// `build_persona_brief`: her disposition as the judge reads it; empty when the card says nothing.
std::string build_persona_brief(const core::CompanionPersona& persona);

// `render_product_qa_pairs`: questions and answers, oldest first.
std::string render_product_qa_pairs(std::span<const std::pair<std::string, std::string>> pairs);

// What the judge is told besides the conversation and the decision's input.
struct PdeCtxExtras {
  bool image_available = false;
  // None when product answers are off; empty when they are on and none was given yet.
  std::optional<std::string> product_qa_recent;
  std::optional<std::string> body_state;
  std::optional<core::Needs> needs;
  std::optional<std::string> event;
  // The answer to the turn's action a rule settled before the judge.
  std::optional<core::ActionResponse> decided;
};

// `build_pde_ctx_decided`: the judge's user message.
std::string build_pde_ctx(const JudgeTranscript& transcript, const core::DecisionInput& input,
                          const PdeCtxExtras& extras);

// `pde_inputs_snapshot`: `companion_decision_events.inputs`, the relationship behind the labels the
// judge was shown.
core::Value pde_inputs_snapshot(const core::Affinity& affinity,
                                const std::optional<core::Needs>& needs);

// `pde_audit_payload`: `companion_decision_events.payload` of a run: its verdict with the
// `reply_mode` and `nudges` of the finished plan and the reasoning, else what it answered and
// reasoned; none when it did neither.
std::optional<core::Value> pde_audit_payload(const PdeDecisionRun& run,
                                             std::optional<core::ReplyMode> mode,
                                             std::optional<core::TurnNudges> nudges);

// `action_type_audit_str`: the audit row's name of what the turn did.
std::string_view action_type_audit_str(core::ActionType action);

} // namespace eros::server::pipeline
