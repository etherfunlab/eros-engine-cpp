// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `drive_chat_burst_for` (`pipeline/stream.rs`) for a 1:1 turn: the reply request sent
// to each model of the chain until one serves it. Its text is streamed as it arrives, or, on a turn
// the output filter takes, held back and rewritten first.

#include "app_state.hpp"
#include "byok.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/post_process.hpp"

#include "eros/core/json.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/tone.hpp"
#include "eros/core/types.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace eros::server::pipeline {

// A provider that accepts the connection and never sends headers gives the attempt up.
inline constexpr std::chrono::seconds STREAM_OPEN_TIMEOUT{20};
// The cap on one model's whole generation.
inline constexpr std::chrono::seconds STREAM_TOTAL_TIMEOUT{120};

// What a burst that answered the user leaves for the end of its turn.
struct BurstOutcome {
  // The one message the user is left with.
  std::vector<ProducedMessage> produced;
  // The user was shown text other than the model's: an output rule matched, or the output filter
  // sent some of its rewrite.
  bool filtered = false;
  // How many models of the chain were given up on.
  std::uint32_t retries_chat = 0;
  // How many models of the output filter's chain were given up on before the one that served.
  std::uint32_t retries_filter = 0;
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
  // `byok::reply_chain` of `req`: the models to try, in order. The models `req` names are not read.
  std::vector<byok::ChatHop> chain;
  std::optional<llm::model_config::DisplayOverride> display_override;
  // What the assistant rows' `metadata` records of the turn.
  std::vector<std::string> trait_tags;
  std::optional<std::string> tier;
  core::MemoryScope memory_scope = core::MemoryScope_default();
  core::AffinityScope affinity_scope;
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTBEGIN(readability-redundant-member-init)
  // The output filter of the turn's tier, and the turn's one draw for its `trigger.random`, none
  // when that is not set.
  std::optional<llm::model_config::ResolvedOutputFilter> filter = {};
  std::optional<double> random_draw = {};
  // The tone the turn drew, `Default` when its roll won none; none for a turn that rolled none.
  std::optional<core::Tone> tone = {};
  // NOLINTEND(readability-redundant-member-init)
};

// Walks the chain. When none of its models serves, a stored fallback phrase takes the reply's
// place; without one the burst ends on an `error` frame and gives none. A chain that ends on a BYOK
// hop gets no phrase, which would hide from the user that their own provider failed.
//
// A BYOK hop posts through its turn's client, is scrubbed by its turn's rules, always shows its
// model, and is recorded as `<id>@byok`. The output filter's own calls go to the platform.
//
// Live, each model tried is a message of its own: `meta`, its deltas, its stored row, `done`. One
// that fails, is cut short, is empty with models left, or comes back as byte-BPE garble is
// `truncated`, and the next continues from it. A repaired garble goes before the fallback phrase.
//
// When `filter`'s trigger lets the turn through, a model given up on leaves neither frame nor row,
// and a garble is repaired and served. The reply reaches the user as the filter's rewrite, or as it
// was when the filter does not take the serving model or fails. A rewrite that breaks off after
// some of it was sent closes its message `truncated`, and another begins.
//
// `sink` is expected to throw once the burst has been cancelled, as `drive_to_exhaustion`'s does.
// Runs on a strand.
boost::asio::awaitable<std::optional<BurstOutcome>> drive_chat_burst_for(BurstInputs in,
                                                                         FrameSink sink);

// `filter_usage_keys`: `usage` without the top-level keys in `hidden`.
std::optional<core::Value> filter_usage_keys(std::optional<core::Value> usage,
                                             const std::set<std::string, std::less<>>& hidden);

// The `error` frame of a chain none of whose models served, by its last failure.
ProtocolFrame chain_failed(std::span<const llm::failure::AttemptFailure> failures);

// A provider that accepts the connection and never sends headers gives the attempt up.
inline constexpr std::chrono::seconds STREAM_OPEN_TIMEOUT{20};
// The cap on one model's whole generation.
inline constexpr std::chrono::seconds STREAM_TOTAL_TIMEOUT{120};

// The failure of an attempt given up by either of them.
llm::failure::AttemptFailure stream_open_timed_out(std::string task, std::string model);
llm::failure::AttemptFailure stream_total_timed_out(std::string task, std::string model);

} // namespace eros::server::pipeline
