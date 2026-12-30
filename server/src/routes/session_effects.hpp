// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/session_effects.rs`: what accepted gives, her needs, her events and a date are
// doing to the persona now, as a text turn sent now would carry them.

#include "app_state.hpp"
#include "http/router.hpp"

namespace eros::server::routes {

// `session_effects::router()`: `GET /v2/comp/session/{session_id}/effects` behind the authenticated
// tree's layers.
void session_effects(http::Router& router, const AppState& state);

} // namespace eros::server::routes
