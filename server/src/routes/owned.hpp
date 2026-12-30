// SPDX-License-Identifier: MIT
#pragma once

// What the routes about a user's own data ask before they answer: that the path's user is the
// caller, and that the path's instance is the caller's.

#include "app_state.hpp"
#include "error.hpp"
#include "http/router.hpp"

#include "eros/core/uuid.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>

namespace eros::server::routes {

// `Extension<AuthUser>`, which `require_auth` sets on every request of the authenticated tree.
core::Uuid caller_of(const http::Request& request);

// `owner_only`: `Forbidden` unless `user_id` is the caller.
std::expected<void, AppError> owner_only(const core::Uuid& user_id, const http::Request& request);

// `require_owned_instance`: `NotFound` unless the instance is active, `Forbidden` unless it is
// `user_id`'s. A BYOC instance passes as a genome one does.
boost::asio::awaitable<std::expected<void, AppError>>
require_owned_instance(AppState state, core::Uuid instance_id, core::Uuid user_id);

} // namespace eros::server::routes
