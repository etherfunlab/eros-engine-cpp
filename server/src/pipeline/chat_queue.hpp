// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/chat_queue.rs`, what the stream route runs a turn with: the turn driven to
// its end, and its queue row settled by how it ended. The worker that drives queued turns is
// stage 5's.

#include "app_state.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/stream.hpp"
#include "rng.hpp"

#include "eros/core/uuid.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>
#include <string>

namespace eros::server::pipeline::chat_queue {

// `TurnOutcome`: `failure` is none for a turn that was served, a silence included.
struct TurnOutcome {
  std::optional<std::string> failure;

  bool operator==(const TurnOutcome&) const = default;
};

// The queue row a turn was claimed as, and the message it answers.
struct ClaimedTurn {
  core::Uuid queue_id;
  core::Uuid user_message_id;
};

// Runs the turn to its end, every frame to `tap`. A turn that sent a `done` was served, whatever
// came after; one that sent none failed when it sent an `error`, with that error's message.
boost::asio::awaitable<TurnOutcome> drive_to_exhaustion(AppState state, TurnInputs in,
                                                        FrameSink tap, Rng* rng);

// `settle_turn` in `SettleMode::TerminalOnFailure`: the queue row goes `done`, or `failed` with a
// notice in the session, unless the message turns out to have been answered. A write that fails is
// a warning.
boost::asio::awaitable<void> settle_turn(AppState state, ClaimedTurn turn, TurnOutcome outcome);

} // namespace eros::server::pipeline::chat_queue
