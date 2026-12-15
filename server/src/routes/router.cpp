// SPDX-License-Identifier: MIT
#include "routes/router.hpp"

#include "routes/health.hpp"

namespace eros::server::routes {

// The authenticated tree takes the state; no route of it is served yet.
http::Router router(const AppState& /*state*/) {
  http::Router router;
  health(router);
  return router;
}

} // namespace eros::server::routes
