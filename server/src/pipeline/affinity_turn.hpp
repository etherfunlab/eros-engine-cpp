// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/post_process.rs`, a turn's affinity pass: the gate, the evaluator's call and
// how its answer is read, the graded write, and the feeling clause's rewrite.

#include "app_state.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/affinity_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::pipeline {

// The longest the evaluator's call may take, its whole chain included.
inline constexpr std::chrono::seconds AFFINITY_EVAL_TIMEOUT{30};

// `parse_affinity_eval`'s result: the signed grades, the two endpoint levels and the reason.
struct AffinityVerdict {
  core::AxisGrades grades;
  core::EndpointLevelReads levels;
  std::string reason;

  bool operator==(const AffinityVerdict&) const = default;
};

// The evaluator's answer. An omitted or null grade is 0 and an omitted or null level holds the
// stored one; an integer in quotes is read. Any other grade, level or direction, and any text that
// is not the verdict's JSON, rejects the whole verdict: all grades 0, no level, no reason.
AffinityVerdict parse_affinity_eval(std::string_view raw);

// The summariser's answer: its trimmed `clause`, none when it is blank or does not read.
std::optional<std::string> parse_affinity_summary(std::string_view raw);

// What the evaluator scores as her line: the text, else for a turn that sends a picture its caption
// or a photo marker, else nothing.
std::string affinity_eval_text(core::ActionType action, std::string_view assistant_msg,
                               const std::optional<std::string>& image_caption);

// Why a turn's event carries no generation when no call was made; none when a call is due.
std::optional<std::string_view> eval_skip_reason(core::ActionType action,
                                                 std::size_t user_msg_chars, bool assistant_empty,
                                                 bool action_turn);

// The event's `context`: `affinity_reason` and `eval_skip_reason`, each when there is one.
core::Value build_affinity_context(std::string_view reason,
                                   std::optional<std::string_view> skip_reason);

// Whether the verdict moves the relationship: a grade that is not 0, or a level that is not 2.
bool movement_turn(const core::AxisGrades& grades, const core::EndpointLevelReads& levels);

// What one evaluation hands back. `skip_reason` marks an answer whose generation has no row;
// `failures` holds every failed hop, also when a later one answered.
struct AffinityEval {
  AffinityVerdict verdict;
  std::optional<std::string> generation_id;
  std::optional<std::string_view> skip_reason;
  std::vector<llm::failure::AttemptFailure> failures;
};

// `evaluate_affinity`: one call of the evaluator, given up after `limit`. A failed call gives an
// empty verdict and its failures. Runs on a strand.
boost::asio::awaitable<AffinityEval>
evaluate_affinity(AppState state, core::Uuid session_id, std::string persona_name,
                  core::Affinity affinity, std::string user_msg, std::string assistant_msg,
                  std::optional<std::string> audit_user,
                  std::chrono::seconds limit = AFFINITY_EVAL_TIMEOUT);

// `run_affinity_turn`'s arguments, under upstream's names.
struct AffinityTurn {
  AppState state;
  core::Uuid session_id;
  core::Uuid user_id;
  core::Uuid instance_id;
  core::CompanionPersona persona;
  core::ActionType action = core::ActionType::ReplyText;
  std::string user_msg;
  std::string eval_text;
  core::AffinityDeltas rule_deltas;
  core::AffinityScope affinity_scope;
  std::optional<core::Uuid> user_message_id;
  std::optional<std::string> client_id;
  bool action_turn = false;
  // The lines a refused action drops by one tier.
  std::vector<core::AffinityLine> tier_drop;
  // Dates the journal's tier rows; UTC without one.
  std::optional<core::tz::Zone> journal_tz;
  // The turn belongs to a date, whose settlement scores it.
  bool activity_turn = false;
};

// `run_affinity_turn`: a turn's whole affinity pass. The verdict and the rule's nudges are written
// in one event, whether or not a call was made or answered; a turn that carried chemistry down a
// tier ends her intimate event; a turn that moved rewrites the feeling clause; and after a judged
// one she may put a choice to the user. Runs on a strand.
boost::asio::awaitable<void> run_affinity_turn(AffinityTurn turn);

// A turn she answered ends a streak of silences.
boost::asio::awaitable<std::expected<void, store::Error>> reset_ghost_streak(store::Pool pool,
                                                                             core::Uuid session_id);

} // namespace eros::server::pipeline
