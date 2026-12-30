// SPDX-License-Identifier: MIT
#pragma once

// Upstream's decision of a 1:1 turn (`run_stream_with`, `pipeline/stream.rs`): the judge or the
// rules, what the engine makes of the verdict, her needs and the tone after it, and the audit row.

#include "pipeline/frames.hpp"
#include "pipeline/transcript.hpp"
#include "pipeline/turn_context.hpp"
#include "pipeline/turn_rules.hpp"
#include "rng.hpp"

#include "eros/core/needs.hpp"
#include "eros/core/tone.hpp"
#include "eros/core/types.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>
#include <string>
#include <vector>

namespace eros::server::pipeline {

// What the judge is told of the turn besides its context, and what the turn can do.
struct JudgeInputs {
  // None leaves the turn to the rules.
  std::optional<llm::model_config::ResolvedPde> pde;
  JudgeTranscript transcript;
  // Whether the turn can show a picture.
  bool image_executor = false;
  // The product questions already answered; none when product answers are off.
  std::optional<std::string> product_qa_recent;
  std::optional<std::string> body_state;
  // Her events in words.
  std::optional<std::string> event;
};

struct TurnDecision {
  core::ActionPlan plan;
  // The needs the reply is written with, and their line.
  std::optional<core::Needs> needs;
  std::optional<std::string> needs_text;
  // None on a turn that rolled for none.
  std::optional<core::Tone> tone;
  // The judge's failed attempts, for the turn's `final` frame.
  std::vector<llm::failure::AttemptFailure> failures;
};

// Asks the judge, its reasoning going to `sink` as it comes, and settles the plan. The message is
// marked read as the judge is asked, and the run recorded, each in a task of its own that outlives
// the turn. `rng` gives, in order: the needs line's draw when there are needs, one for each of the
// five tones, and the nudges' on a turn that rolls them. Runs on a strand.
boost::asio::awaitable<TurnDecision> decide_turn(Turn turn, TurnRules rules, JudgeInputs ask,
                                                 FrameSink sink, Rng* rng);

} // namespace eros::server::pipeline
