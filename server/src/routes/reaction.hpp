// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/reaction.rs`: the user's reaction on a message of hers, set and cleared, and
// the deployment's allowed range. The views of a stored reaction are in `routes/receipts.hpp`.

#include "app_state.hpp"
#include "http/router.hpp"

namespace eros::server::routes {

// `reaction::router()`, behind the authenticated tree's layers.
void reaction(http::Router& router, const AppState& state);

} // namespace eros::server::routes
