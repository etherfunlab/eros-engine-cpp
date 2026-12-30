// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/speech.rs`: her stored chat messages, prepared for a text-to-speech voice.

#include "app_state.hpp"
#include "http/router.hpp"

namespace eros::server::routes {

// `speech::router()`: `POST /comp/chat/{session_id}/messages/speech` behind the authenticated
// tree's layers. It answers as JSON, or as a stream that ends with its client.
void speech(http::Router& router, const AppState& state);

} // namespace eros::server::routes
