// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/group_director.rs`: one streamed call per group turn that casts who speaks.
// The turn itself, which calls it, is upstream's `run_group_turn`.

#include "app_state.hpp"
#include "pipeline/reasoning_call.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/group.hpp"
#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::pipeline {

inline constexpr std::string_view DIRECTOR_TASK = "group_director";

// What the director is told of a seated member. The views are the caller's.
struct DirectorSeat {
  std::string_view name;
  // The genome's `tip_personality`.
  std::optional<std::string_view> personality;
  core::BondLabel bond = core::BondLabel::Acquaintance;
  core::ChemistryLabel chemistry = core::ChemistryLabel::Spark;
  std::uint8_t rung = 0;
};

// `director_context`: the user message of the call.
std::string director_context(std::optional<std::string_view> title,
                             std::span<const DirectorSeat> seats, bool image_available,
                             std::string_view transcript,
                             std::span<const std::string> mention_names, std::string_view latest);

// `director_response_format`: the strict schema of a verdict over the handles seated this turn.
core::Value director_response_format(std::size_t seat_count);

using DirectorRun = JudgeRun<core::DirectorVerdict>;

// `run_director`: `ctx` is `director_context`'s text. The reasoning goes to `on_reasoning` as it
// arrives. A cancelled call throws `operation_aborted`. Runs on a strand.
boost::asio::awaitable<DirectorRun> run_director(AppState state, core::Uuid group_session_id,
                                                 llm::model_config::ResolvedGroupDirector director,
                                                 std::string ctx, std::size_t seat_count,
                                                 ReasoningSink on_reasoning);

// What `run_group_turn` makes of a run.
struct DirectorCast {
  // Who speaks, in order. Never empty: a run without a usable cue has every seat answer with text.
  std::vector<core::Cue> cues;
  // The `status` of the audit row: the run's, but `empty` when a verdict was read and none of its
  // speakers is seated.
  std::string_view status;
};
DirectorCast director_cast(const DirectorRun& run, std::size_t seat_count, bool image_available);

// `director_audit_payload`: the verdict with a `reasoning` key, or `{raw, reasoning}` when nothing
// parsed; none when the run gave neither.
std::optional<core::Value> director_audit_payload(const DirectorRun& run);

// `record_director_event`: the run's row in `engine.companion_decision_events`. A failed write is
// logged. `status` is `DirectorCast`'s, `inputs` the snapshot of what the director was shown.
boost::asio::awaitable<void> record_director_event(store::Pool pool, core::Uuid user_id,
                                                   core::Uuid group_session_id,
                                                   core::Uuid user_message_id, std::string status,
                                                   DirectorRun run, core::Value inputs);

} // namespace eros::server::pipeline
