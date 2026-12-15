// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes::router(state)`: every route this build serves.

#include "app_state.hpp"
#include "http/router.hpp"

namespace eros::server::routes {

http::Router router(const AppState& state);

} // namespace eros::server::routes
