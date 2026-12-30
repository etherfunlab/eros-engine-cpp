// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `product_qa` arm (`run_stream_with`, `pipeline/stream.rs`): an answer about the
// product and not from her, by a model of its own. It reads no persona and no history of the chat,
// and leaves the relationship alone.

#include "app_state.hpp"
#include "pipeline/frames.hpp"

#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>
#include <string>
#include <vector>

namespace eros::server::pipeline {

// The task of the call, of its failures and of its generations.
inline constexpr std::string_view PRODUCT_QA_TASK = "chat_product_qa";

struct ProductQuestion {
  AppState state;
  core::Uuid session_id;
  core::Uuid user_message_id;
  llm::model_config::ResolvedProductQa config;
  std::string question;
  // The questions answered before, `render_product_qa_pairs`; empty when there are none.
  std::string recent;
  std::optional<std::string> tier;
  // What failed before the answer, first in the `final` frame.
  std::vector<llm::failure::AttemptFailure> failures;
};

// Marks the user's row, streams the answer as one message from the first model that gives any text,
// and stores it. A model that breaks off after some text ends it there, `truncated`. With no text
// from any model the stored fallback phrase stands in; without one the turn ends on `error` with
// nothing stored. A model given up on that named its generation has it recorded all the same.
//
// `sink` is expected to throw once the turn has been cancelled. Runs on a strand.
boost::asio::awaitable<void> answer_product_question(ProductQuestion in, FrameSink sink);

} // namespace eros::server::pipeline
