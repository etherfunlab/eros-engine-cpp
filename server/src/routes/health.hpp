// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/health.rs`: the public liveness probe. It reads no state and touches no
// database, so it answers while Postgres is down.

#include "http/router.hpp"

#include "eros/core/time.hpp"

#include <string>

namespace eros::server::routes {

// The body of `GET /healthz` at `now`: upstream's `HealthResponse` with this implementation's name
// and version, and `now` as chrono's `to_rfc3339` writes it (`+00:00`, the fraction as `AutoSi`).
std::string health_body(core::Timestamp now);

// `health::router()`: `GET /healthz`.
void health(http::Router& router);

} // namespace eros::server::routes
