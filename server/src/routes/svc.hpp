// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/svc.rs`: the service routes under `/svc/v1`, admitted by a shared secret in a
// header of their own and never by a user token. They are sub-trees, each with a secret of its own:
//
// - insights (`x-insights-export-secret`): `insights/changes`, `memories/changes`,
//   `insights/deletions`;
// - facts (`x-facts-export-secret`): `facts/changes`, `facts/deletions`;
// - either of those two: `rows/deletions`;
// - user erase (`x-user-erase-secret`): `users/{user_id}/erase`;
// - genome write: `routes/genomes.hpp`.

#include "app_state.hpp"
#include "error.hpp"
#include "http/router.hpp"

#include <boost/beast/http/message.hpp>

#include <expected>
#include <span>
#include <string_view>

namespace eros::server::routes {

inline constexpr std::string_view EXPORT_SECRET_HEADER = "x-insights-export-secret";
inline constexpr std::string_view FACTS_SECRET_HEADER = "x-facts-export-secret";
inline constexpr std::string_view ERASE_SECRET_HEADER = "x-user-erase-secret";

// `admit_with`: 403 unless `header` carries one of `keys`. `what` names the sub-tree in the error.
std::expected<void, AppError> admit_with(const boost::beast::http::request_header<>& head,
                                         std::span<const std::string_view> keys,
                                         std::string_view header, std::string_view what);

// `svc::router()`, `facts_router()`, `erase_router()` and `rows_router()`, each only when the
// deployment has a key for it: a sub-tree without one answers as any unknown path does.
void svc(http::Router& router, const AppState& state);

} // namespace eros::server::routes
