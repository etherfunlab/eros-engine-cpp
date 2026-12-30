// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/insight.rs`: `/v2/comp/instance/{instance_id}/insight/{character,user}`, the
// two sides of one relationship's conversation-derived profile.

#include "app_state.hpp"
#include "http/router.hpp"

namespace eros::server::routes {

// `insight::router()`, behind the authenticated tree's layers.
void insight(http::Router& router, const AppState& state);

} // namespace eros::server::routes
