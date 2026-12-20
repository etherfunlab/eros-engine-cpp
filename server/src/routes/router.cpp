// SPDX-License-Identifier: MIT
#include "routes/router.hpp"

#include "auth/middleware.hpp"
#include "routes/health.hpp"

namespace eros::server::routes {

// The authenticated tree takes the state; no route of it is served yet.
http::Router router(const AppState& /*state*/) {
  http::Router router;
  health(router);
  return router;
}

http::Layers authenticated(const AppState& state) {
  return {auth::require_caller_secret(state.config), auth::require_auth(state.auth)};
}

} // namespace eros::server::routes
