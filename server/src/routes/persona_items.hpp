// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/persona_items.rs`: `/v2/comp/instance/{instance_id}/items`, the persona's
// items and wardrobe. A genome's presets are listed first and cannot be deleted; a BYOC instance
// lists its own rows only, as its presets belong to the card the caller holds.

#include "app_state.hpp"
#include "http/router.hpp"

namespace eros::server::routes {

// `persona_items::router()`, behind the authenticated tree's layers.
void persona_items(http::Router& router, const AppState& state);

} // namespace eros::server::routes
