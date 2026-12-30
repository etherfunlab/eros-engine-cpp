// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/activity.rs`, what a send reads of dates: which session holds a turn's
// relationship state, and whether a send may go ahead. Opening and settling a date are stage 5's.

#include "app_state.hpp"
#include "error.hpp"

#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/activity.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <string>

namespace eros::server::pipeline::activity {

// Where a turn's relationship state lives: the parent session for a date's sub-session, with the
// date played in it; any other session itself.
struct TurnSession {
  core::Uuid relationship;
  std::optional<store::repo::activity::ActivityRecord> activity;
};

boost::asio::awaitable<std::expected<TurnSession, store::Error>>
turn_session(store::Pool pool, core::Uuid session_id);

// `ended`: 409 `activity_ended`, the answer of a date's own session once its clock is out.
AppError ended();

// Whether a send may go ahead, checked before it writes anything. A retry of a stored send always
// may; a date's own session takes sends while the date runs, and nothing else is sent while a date
// of the instance does. An invitation also needs a genome persona and no unanswered life choice.
boost::asio::awaitable<std::expected<void, AppError>>
admit_send(AppState state, store::repo::chat::ChatSession session, core::Uuid instance_id,
           std::string client_msg_id, std::optional<core::UserAction> action, bool byoc,
           core::Timestamp now);

} // namespace eros::server::pipeline::activity
