// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/chat_queue.rs`: a turn driven to its end and its queue row settled by how it
// ended, and the worker that does both for the turns the async route queues.

#include "app_state.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/semaphore.hpp"
#include "pipeline/stream.hpp"
#include "rng.hpp"

#include "eros/store/error.hpp"
#include "eros/store/repo/chat_queue.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>

namespace eros::server::pipeline::chat_queue {

using store::repo::chat_queue::ClaimedTurn;

// `TurnOutcome`: `failure` is none for a turn that was served, a silence included.
struct TurnOutcome {
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTNEXTLINE(readability-redundant-member-init)
  std::optional<std::string> failure = {};
  // Whether no other attempt could serve the turn: upstream's `Unservable`.
  bool unservable = false;

  bool operator==(const TurnOutcome&) const = default;
};

// What a failure means: the worker's turn goes back to the queue until it has had
// `CHAT_QUEUE_MAX_ATTEMPTS` attempts, while one a request waits on has a single attempt.
enum class SettleMode : std::uint8_t { Ladder, TerminalOnFailure };

// Runs the turn to its end, every frame to `tap`. A turn that sent a `done` was served, whatever
// came after; one that sent none failed when it sent an `error`, with that error's message.
boost::asio::awaitable<TurnOutcome> drive_to_exhaustion(AppState state, TurnInputs in,
                                                        FrameSink tap, Rng* rng);

// `settle_turn`: the queue row of a served turn goes `done`. That of a failed one goes back to
// `pending` while `mode` leaves it an attempt, else `failed` with a notice in the session, or
// `done` when its message turns out to have been answered. An unservable turn goes `failed` at
// once. A write that fails is a warning.
boost::asio::awaitable<void> settle_turn(AppState state, ClaimedTurn turn, TurnOutcome outcome,
                                         SettleMode mode);

// `drain_once`, one pass of the worker: the stale claims reaped, then turns claimed and each run
// apart, until nothing can be claimed or `permits` has none left. How many were claimed.
boost::asio::awaitable<std::expected<std::size_t, store::Error>> drain_once(AppState state,
                                                                            Semaphore permits);

// `worker`: a pass at every tick and at every wake of `chat_queue_notify`, for ever. A pass that
// fails is a warning.
//
// No wake is lost. A pass starts after the wake that asked for it and claims until the queue is
// empty or every permit is out, and a turn is committed before its wake; so where the tick takes a
// wake's place, its pass sees that turn too. A pass that ran out of permits is taken up by the wake
// of the next turn to finish, which gives its permit back first.
boost::asio::awaitable<void> worker(AppState state);

} // namespace eros::server::pipeline::chat_queue
