// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/persona.rs`: the picture composer on its own, outside any chat turn.

#include "app_state.hpp"
#include "error.hpp"
#include "http/router.hpp"

#include "eros/llm/failure.hpp"

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace eros::server::routes {

// `compose_chain_exhausted`: the error of a composer's chain that gave no prompt: its last failure,
// with the provider's own status. A chain without one, whose models all answered and gave nothing
// of use, is a 502 that names `last_failure`.
AppError compose_chain_exhausted(std::span<const llm::failure::AttemptFailure> failures,
                                 const std::optional<std::string>& last_failure,
                                 std::string_view task);

// `persona::router()`: `POST /persona/{instance_id}/image/compose` behind the authenticated tree's
// layers. It answers as a stream that ends with its client, or as JSON when the body asks for it.
void persona(http::Router& router, const AppState& state);

} // namespace eros::server::routes
