// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `AppState`, as far as the routes ported so far need it. Copies share everything.
// Logging is process-wide (`log.hpp`), as tracing's subscriber is.

#include "config/env.hpp"

#include "eros/store/pool.hpp"

#include <memory>

namespace eros::server {

struct AppState {
  std::shared_ptr<const config::Env> config;
  store::Pool pool;
};

} // namespace eros::server
