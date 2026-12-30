// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/user_rows.rs`: a user's own ledger facts, the same facts by group, and their
// extracted profile memories, `/v2/comp/user/{user_id}/*`: listed, and deleted one at a time.

#include "app_state.hpp"
#include "http/router.hpp"

namespace eros::server::routes {

// `user_rows::router()`, behind the authenticated tree's layers.
void user_rows(http::Router& router, const AppState& state);

} // namespace eros::server::routes
