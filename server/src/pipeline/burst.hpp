// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `drive_chat_burst_for` (`pipeline/stream.rs`) in its live mode, for a 1:1 turn: the
// reply request sent to each model of the chain until one serves it, its text streamed as it
// arrives. The buffered mode of an LLM output filter and a user's own endpoints are stage 5's.

#include "app_state.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/post_process.hpp"

#include "eros/core/json.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/types.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace eros::server::pipeline {

// What a burst that answered the user leaves for the end of its turn.
struct BurstOutcome {
  // The one message the user is left with.
  std::vector<ProducedMessage> produced;
  bool filtered = false;
  // How many models of the chain were given up on.
  std::uint32_t retries_chat = 0;
  // The reply came out empty: the turn stands as a silence, and is not counted as an answer.
  bool ghost_fallback = false;
  // Every transport and status failure on the way, `ChainExhausted` last when none served.
  std::vector<llm::failure::AttemptFailure> failures;
};

struct BurstInputs {
  AppState state;
  core::Uuid session_id;
  core::Uuid user_message_id;
  core::ActionType plan_action = core::ActionType::ReplyText;
  llm::openrouter::ChatRequest req;
  std::optional<llm::model_config::DisplayOverride> display_override;
  // What the assistant rows' `metadata` records of the turn.
  std::vector<std::string> trait_tags;
  std::optional<std::string> tier;
  core::MemoryScope memory_scope = core::MemoryScope_default();
  core::AffinityScope affinity_scope;
};

// Walks the chain, `req.model` and then `req.fallback_model`. Each model tried is a message of its
// own: `meta`, its deltas, its stored row, `done`. One that fails, is cut short, is empty with
// models left, or comes back as byte-BPE garble is `truncated`, and the next continues from it.
// When none serves, a repaired garble or a stored fallback phrase takes its place; without either
// the burst ends on an `error` frame and gives none. Runs on a strand.
boost::asio::awaitable<std::optional<BurstOutcome>> drive_chat_burst_for(BurstInputs in,
                                                                         FrameSink sink);

// `reply_chain` of a turn on the deployment's own models: `model` and then the fallbacks, the empty
// ones left out.
std::vector<std::string> reply_chain(const llm::openrouter::ChatRequest& req);

// `filter_usage_keys`: `usage` without the top-level keys in `hidden`.
std::optional<core::Value> filter_usage_keys(std::optional<core::Value> usage,
                                             const std::set<std::string, std::less<>>& hidden);

// The `error` frame of a chain none of whose models served, by its last failure.
ProtocolFrame chain_failed(std::span<const llm::failure::AttemptFailure> failures);

} // namespace eros::server::pipeline
