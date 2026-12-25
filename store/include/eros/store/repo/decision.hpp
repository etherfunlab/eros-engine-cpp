// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `DecisionEventRepo` (`decision.rs`): the append-only audit of the PDE judge and the
// group director, `engine.companion_decision_events`.

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <string>

namespace eros::store::repo::decision {

// `DecisionEventInsert`. `payload` is the full verdict when the judge's answer parsed, or its raw
// text on a parse error. `proposed_action` is the judge's action before the guardrails, none
// unless `status` is `ok`. `inputs` is the engine's own snapshot the judge was shown.
// `llm_attempts` and `gateway_errors` are the failures of the chains behind the call as JSON
// arrays, none when nothing failed.
struct DecisionEventInsert {
  core::Uuid run_id;
  core::Uuid user_id;
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::optional<core::Uuid> session_id = {};
  std::optional<core::Uuid> message_id = {};
  std::string status;
  std::optional<std::string> action = {};
  std::optional<std::string> proposed_action = {};
  std::optional<core::Value> payload = {};
  std::optional<core::Value> inputs = {};
  // What the generation's `record` returned.
  std::optional<std::string> generation_id = {};
  std::optional<core::Value> llm_attempts = {};
  std::optional<core::Value> gateway_errors = {};
  // NOLINTEND(readability-redundant-member-init)
};

// `DecisionEventRepo::record`: appends one row.
boost::asio::awaitable<std::expected<void, Error>> record(Pool pool, DecisionEventInsert ev);

} // namespace eros::store::repo::decision
