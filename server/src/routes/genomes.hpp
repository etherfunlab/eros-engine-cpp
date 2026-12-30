// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/genomes.rs`: creating and updating a persona genome from an `eros-character`
// card. The caller is admitted by `x-genome-write-secret`, never by a user token.
//
// No error built here quotes card text.

#include "app_state.hpp"
#include "http/router.hpp"

#include <string_view>

namespace eros::server::routes {

inline constexpr std::string_view GENOME_SECRET_HEADER = "x-genome-write-secret";

// `genomes::router()`, only when the deployment has a key for it: `POST /svc/v1/genomes` and
// `PUT /svc/v1/genomes/{id}`.
void genomes(http::Router& router, const AppState& state);

} // namespace eros::server::routes
