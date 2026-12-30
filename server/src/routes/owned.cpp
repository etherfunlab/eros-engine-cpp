// SPDX-License-Identifier: MIT
#include "routes/owned.hpp"

#include "eros/store/repo/persona.hpp"

namespace eros::server::routes {

core::Uuid caller_of(const http::Request& request) {
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  return *request.user;
}

std::expected<void, AppError> owner_only(const core::Uuid& user_id, const http::Request& request) {
  if (user_id != caller_of(request)) {
    return std::unexpected(AppError::forbidden("not your data"));
  }
  return {};
}

boost::asio::awaitable<std::expected<void, AppError>>
require_owned_instance(AppState state, core::Uuid instance_id, core::Uuid user_id) {
  const auto gate = co_await store::repo::persona::load_instance_gate(state.pool, instance_id);
  if (!gate) {
    co_return std::unexpected(AppError::sqlx(gate.error()));
  }
  if (!*gate) {
    co_return std::unexpected(AppError::not_found("no such instance"));
  }
  if ((*gate)->owner_uid != user_id) {
    co_return std::unexpected(AppError::forbidden("not your data"));
  }
  co_return std::expected<void, AppError>{};
}

} // namespace eros::server::routes
