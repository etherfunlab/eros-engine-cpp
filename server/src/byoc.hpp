// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `byoc.rs`, its admission: a sealed card is accepted only from a caller holding the
// deployment's secret. Opening the card, and the BYOC instance it serves, are stage 5's.

#include "error.hpp"

#include <boost/beast/http/message.hpp>

#include <expected>
#include <span>
#include <string_view>

namespace eros::server::byoc {

// The request header carrying the deployment's caller secret.
inline constexpr std::string_view CALLER_SECRET_HEADER = "x-byoc-caller-secret";

// `admit`: the key the caller presented, or 403 `byoc_forbidden`.
std::expected<std::string_view, AppError> admit(std::span<const std::string_view> keys,
                                                const boost::beast::http::request_header<>& head);

// `unsupported`: 400 `byoc_unsupported` for a route that cannot serve a BYOC instance.
AppError unsupported(std::string_view route);

} // namespace eros::server::byoc
