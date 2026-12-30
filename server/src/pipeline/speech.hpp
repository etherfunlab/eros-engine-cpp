// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/speech.rs`: her stored chat lines, prepared for a text-to-speech voice. A
// model puts inline audio tags into each line; nothing is written but the generations.

#include "app_state.hpp"
#include "pipeline/frames.hpp"

#include "eros/core/json.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::pipeline {

// `tone_sentence`: what the model is told of the tone a line was written in, from the row's
// `metadata.tone`; none for `default`, a tone it does not know, or no tone.
std::optional<std::string> tone_sentence(std::optional<std::string_view> tone);

// `row_scope`: the row's `metadata.affinity_scope`; the default scope when there is none or it does
// not read.
core::AffinityScope row_scope(const std::optional<core::Value>& metadata);

// A row before the line.
struct EarlierLine {
  std::string role;
  std::string content;
};

// `SpeechInput`: what one line is prepared from.
struct SpeechInput {
  // The persona's own system prompt.
  std::string persona_head;
  // `ResolvedSpeech::base`.
  std::string base;
  // Whether the line may be rephrased.
  bool rewrite = false;
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTBEGIN(readability-redundant-member-init)
  // The row's `metadata.tone`.
  std::optional<std::string> tone = {};
  std::optional<std::string> relationship = {};
  // Oldest first.
  std::vector<EarlierLine> earlier = {};
  // NOLINTEND(readability-redundant-member-init)
  // The stored text.
  std::string line;
};

// `build_speech_messages`: the request's system and user message. Blank earlier rows are left out,
// and their whole block when none is left.
std::vector<llm::openrouter::ChatMessage> build_speech_messages(const SpeechInput& in);

// `SpeechJob`: one request, its session already checked by the route.
struct SpeechJob {
  core::Uuid session_id;
  // The session whose affinity a turn here reads: a date's parent, any other session itself.
  core::Uuid relationship;
  core::Uuid instance_id;
  std::vector<core::Uuid> message_ids;
  bool rewrite = false;
};

// `run_speech`: prepares every message at once. The frames of one are `delta`s and then `done`, or
// `item_error`; those of different messages interleave, and each names its message by UUID. After
// all of them comes one `final`. When the persona cannot be read there is one `error` frame and
// nothing else. A cancelled call throws `operation_aborted`. Runs on a strand.
boost::asio::awaitable<void> run_speech(AppState state, SpeechJob job,
                                        llm::model_config::ResolvedSpeech resolved, FrameSink sink);

} // namespace eros::server::pipeline
