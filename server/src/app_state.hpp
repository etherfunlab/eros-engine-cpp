// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `AppState`, as far as the routes ported so far need it. Copies share everything.
// Logging is process-wide (`log.hpp`), as tracing's subscriber is.

#include "auth/jwt.hpp"
#include "config/env.hpp"

#include "eros/store/pool.hpp"

#include <memory>

namespace eros::server {

struct AppState {
  std::shared_ptr<const config::Env> config;
  store::Pool pool;
  // Upstream's `auth`: the bearer-token verifier `require_auth` uses.
  std::shared_ptr<const auth::Verifier> auth;
};

} // namespace eros::server
