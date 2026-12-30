// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/world_town.rs`: the town's feed and the user's comments on it.

#include "app_state.hpp"
#include "http/router.hpp"

namespace eros::server::routes {

// `world_town::router()`: `GET /world/town/{user_id}/feed` and
// `POST /world/town/{user_id}/posts/{post_id}/comments`, behind the authenticated tree's layers.
void world_town(http::Router& router, const AppState& state);

} // namespace eros::server::routes
