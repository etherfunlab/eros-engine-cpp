// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/bff/affinity.rs`: `/bff/v1/comp/affinity/*` and `/bff/v1/comp/affinities/*`,
// a session's latest affinity event, which a client may wait for, its affinity now, and the list
// of a user's affinities.

#include "app_state.hpp"
#include "http/router.hpp"

namespace eros::server::routes {

// `bff::affinity::router()`, behind the authenticated tree's layers.
void bff_affinity(http::Router& router, const AppState& state);

} // namespace eros::server::routes
