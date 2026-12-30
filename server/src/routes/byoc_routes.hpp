// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/byoc.rs`: `POST /v2/comp/byoc/init` draws a key and its ticket, and
// `POST /v2/comp/byoc/create` turns a ticketed key into an instance. The file is not named `byoc`
// because `"byoc.hpp"` beside it would no longer mean upstream's `byoc.rs`.

#include "app_state.hpp"
#include "http/router.hpp"

#include "eros/core/json_read.hpp"

#include <string>

namespace eros::server::routes {

// `ByocCreateRequest` (`deny_unknown_fields`): what `init` answered, as base64url.
struct ByocCreateRequest {
  std::string key;
  std::string ticket;
};

ByocCreateRequest read_byoc_create_request(core::json::JsonReader& reader);

// `byoc::router()`, on the authenticated tree. The routes are there whether or not the deployment
// has a BYOC secret; without one they answer 403.
void byoc(http::Router& router, const AppState& state);

} // namespace eros::server::routes
