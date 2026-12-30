// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/voice.rs`: a turn of a voice call, and where the user cut in on it.

#include "app_state.hpp"
#include "http/router.hpp"

namespace eros::server::routes {

// `voice::router()`, behind the authenticated tree's layers:
//
// - `POST /comp/voice/{session_id}/turn/stream`: always a stream, which ends with its client;
// - `POST /comp/voice/{session_id}/turn/interrupt`.
void voice(http::Router& router, const AppState& state);

} // namespace eros::server::routes
