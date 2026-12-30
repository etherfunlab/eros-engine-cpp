// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/activities.rs`: the user ends a date, or collects the result of one whose
// clock ran out.

#include "app_state.hpp"
#include "http/router.hpp"

namespace eros::server::routes {

// `activities::router()`: `POST /v2/comp/session/{session_id}/activities/{activity_id}/end` behind
// the authenticated tree's layers. `session_id` is the session the invitation was sent in.
void activities(http::Router& router, const AppState& state);

} // namespace eros::server::routes
