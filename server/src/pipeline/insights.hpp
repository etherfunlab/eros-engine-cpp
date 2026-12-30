// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/post_process.rs`, the insight chains of a turn. Each reads one user message
// and one assistant message, writes an audit row for every model call that was answered, and only
// logs what fails.

#include "app_state.hpp"

#include "eros/core/uuid.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>
#include <string>

namespace eros::server::pipeline {

// What every chain reads of a turn.
struct InsightTurn {
  // Where the messages are: the turn's session, or the group's.
  core::Uuid session_id;
  // The assistant message.
  core::Uuid message_id;
  std::string user_msg;
  std::string assistant_msg;
  // The caller's `audit.user`; none on a group turn.
  std::optional<std::string> audit_user;
};

// `extract_insights`, the human chain: the facts the user's line states, into the user's ledger,
// and the rebuild of the user's profile once `REBUILD_K` facts wait. Off without
// `[tasks.insight_extraction]`, and for a blank user line. Runs on a strand.
boost::asio::awaitable<void> extract_insights(AppState state, InsightTurn turn, core::Uuid user_id);

// `extract_character_insights`: what the character said of herself, merged into the instance's
// `character_insights`. `live_session_id` is the session whose archive deletes that row: the turn's
// own, or a group speaker's member session. Off without `[tasks.character_insight_extraction]`, and
// for a blank assistant line. Runs on a strand.
boost::asio::awaitable<void> extract_character_insights(AppState state, InsightTurn turn,
                                                        core::Uuid live_session_id,
                                                        core::Uuid instance_id);

// `extract_user_insights`: what the user has shown inside this relationship, merged into the
// instance's `user_insights`, as the character chain does. Off without
// `[tasks.user_insight_extraction]`, and when either line is blank. Runs on a strand.
boost::asio::awaitable<void> extract_user_insights(AppState state, InsightTurn turn,
                                                   core::Uuid live_session_id,
                                                   core::Uuid instance_id);

} // namespace eros::server::pipeline
