// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/bff/companion.rs`: the frontend-shaped history and start routes,
// `/bff/v1/comp/chat/*`.

#include "app_state.hpp"
#include "http/router.hpp"
#include "routes/companion.hpp"

#include "eros/core/json_read.hpp"

#include <cstdint>
#include <optional>

namespace eros::server::routes {

// `BffStartRequest`: `StartChatRequest` and the page size of the history that comes with it.
struct BffStartRequest {
  StartChatRequest start;
  std::optional<std::int64_t> history_limit;

  bool operator==(const BffStartRequest&) const = default;
};

BffStartRequest read_bff_start_request(core::json::JsonReader& reader);

// `bff::companion::router()`, behind the authenticated tree's layers.
void bff_companion(http::Router& router, const AppState& state);

} // namespace eros::server::routes
