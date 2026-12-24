// SPDX-License-Identifier: MIT
#pragma once

// What every pipeline of upstream's `pipeline/mod.rs` shares: the conversation signals a decision
// reads, and the audit of a billable generation.

#include "eros/core/affinity.hpp"
#include "eros/core/json.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>
#include <string>

namespace eros::server::pipeline {

// The signals of a session over its text-channel user rows, those before `before` when set, so the
// turn's own row is neither counted nor read as a gap of zero. A failed read counts none.
boost::asio::awaitable<core::ConversationSignals>
compute_signals_for_session(store::Pool pool, core::Uuid session_id, core::Affinity affinity,
                            std::optional<core::Uuid> before);

// `GenerationRecord`: one billable generation as its caller knows it. `model` is the configured
// slug, `served_model` what the provider named.
struct GenerationRecord {
  std::string task;
  std::optional<core::Uuid> session_id;
  std::optional<std::string> generation_id;
  std::optional<std::string> model;
  std::optional<std::string> served_model;
  std::optional<core::Value> usage;
};

// Log one completed call and store its `engine.llm_generations` row, waiting at most two seconds.
// The generation id when its row is committed, which a child row may then reference; none without
// one, or when the write failed. Runs on a strand.
boost::asio::awaitable<std::optional<std::string>> record_generation(store::Pool pool,
                                                                     GenerationRecord rec);

} // namespace eros::server::pipeline
