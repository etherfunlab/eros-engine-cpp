// SPDX-License-Identifier: MIT
#pragma once

// Upstream's input filter (`run_input_filter`, `pipeline/stream.rs`): a model that rewrites a user
// message with no meaning in it before the turn is built from it.

#include "app_state.hpp"

#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::pipeline {

// `InputFilterVerdict`: what the model answers.
struct InputFilterVerdict {
  bool rewrite = false;
  std::optional<std::string> content;
  std::optional<std::string> reason;

  bool operator==(const InputFilterVerdict&) const = default;
};

// The verdict in a model's answer; none when it holds none.
std::optional<InputFilterVerdict> parse_input_filter_verdict(std::string_view text);

// Why a rewrite is not taken: `content_filter` or `refusal_pattern`. A short one is, as a user's
// messages are.
std::optional<std::string_view>
rewrite_content_invalidity(std::string_view text, const std::optional<std::string>& finish_reason);

struct InputRewrite {
  std::string rewritten_text;
  // The model the provider named, else the one asked.
  std::string filter_model;
  // Never blank.
  std::optional<std::string> reason;
  std::optional<std::string> f_generation_id;
};

struct InputFilterRun {
  // None keeps the message as it is.
  std::optional<InputRewrite> rewrite;
  // The models given up on for a transport or status failure.
  std::vector<llm::failure::AttemptFailure> failures;
};

// Asks each model of `filter`'s chain in turn. Only a failed call or an empty answer moves on to
// the next; any other answer settles it, and one without a usable rewrite keeps the message. The
// caller has drawn against `filter.probability`. Runs on a strand.
boost::asio::awaitable<InputFilterRun>
run_input_filter(AppState state, core::Uuid session_id,
                 llm::model_config::ResolvedInputFilter filter, std::string recent_transcript,
                 std::string raw_input);

struct FilteredInput {
  // The text the turn goes on with, when it was rewritten and the rewrite is stored.
  std::optional<std::string> user_text;
  // For the turn's `final` frame.
  std::vector<llm::failure::AttemptFailure> failures;
};

// `run_input_filter` over a stored user message, with its failures and its rewrite written to the
// row. A write that fails is logged; a rewrite that is not stored does not count, since the reply
// is built from the row. Runs on a strand.
boost::asio::awaitable<FilteredInput>
filter_user_message(AppState state, core::Uuid session_id, core::Uuid user_message_id,
                    llm::model_config::ResolvedInputFilter filter, std::string recent_transcript,
                    std::string raw_input);

} // namespace eros::server::pipeline
