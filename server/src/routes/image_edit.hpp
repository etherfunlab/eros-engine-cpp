// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/image_edit.rs`: a picture she sent, revised. The engine writes the prompt of
// the new picture and stores it as an ordinary picture turn; the client draws it.

#include "app_state.hpp"
#include "error.hpp"
#include "http/router.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>

namespace eros::server::routes {

// A message that holds a picture, in a session of the caller's.
struct ImageTurn {
  store::repo::chat::ChatSession session;
  store::repo::chat::ChatMessage message;
  // Its `metadata.image`.
  core::Value marker;
};

// What a route about a picture asks first, the video prompt's too: the session is `user_id`'s (404,
// 403) and no group (409), the message is in it (404) and holds a picture (409).
boost::asio::awaitable<std::expected<ImageTurn, AppError>>
image_turn(AppState state, core::Uuid session_id, core::Uuid message_id, core::Uuid user_id);

// `image_edit::router()`: `POST /v2/comp/session/{session_id}/message/{message_id}/image/edit`
// behind the authenticated tree's layers. It ends with its client; what follows a stored turn does
// not.
void image_edit(http::Router& router, const AppState& state);

} // namespace eros::server::routes
