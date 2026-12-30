// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes::router(state)`: every route this build serves.

#include "app_state.hpp"
#include "http/router.hpp"

namespace eros::server::routes {

http::Router router(const AppState& state);

// The layers of the authenticated tree, outermost first: the caller-secret gate, then
// `require_auth`, as upstream's `.layer(require_auth).layer(require_caller_secret)`.
http::Layers authenticated(const AppState& state);

} // namespace eros::server::routes
