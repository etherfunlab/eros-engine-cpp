// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `auth/middleware.rs`: the two layers of the authenticated tree. Neither reads the
// request's body.

#include "auth/jwt.hpp"
#include "config/env.hpp"
#include "http/router.hpp"

#include <memory>
#include <string_view>

namespace eros::server::auth {

// The header that carries the deployment's caller secret (`CALLER_SECRET`).
inline constexpr std::string_view kCallerSecretHeader = "x-caller-secret";

// `require_auth`: the `Authorization` header's value, visible ASCII and starting `Bearer `,
// verified by `verifier`, else 401 with no body. The request goes on with its user id set.
http::Layer require_auth(std::shared_ptr<const Verifier> verifier);

// `require_caller_secret`: with `keys(Gate::Caller)` empty it passes every request; else the
// `x-caller-secret` header's bytes must equal one of the keys, each compared in constant time,
// else 403 with upstream's `caller_forbidden` body.
http::Layer require_caller_secret(std::shared_ptr<const config::Env> config);

} // namespace eros::server::auth
