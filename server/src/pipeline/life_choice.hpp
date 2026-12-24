// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/life_choice.rs`: the choices the persona puts to the user.

#include "app_state.hpp"
#include "error.hpp"

#include "eros/core/uuid.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>

namespace eros::server::pipeline::life_choice {

// An ordinary message answers the choice that was pending when it was sent: the choice settles as
// `ignored`, unless she is apart from the user or another answer came first. True when it did.
boost::asio::awaitable<std::expected<bool, AppError>>
convert_ignored_ask(AppState state, core::Uuid session_id, core::Uuid instance_id,
                    core::Uuid user_message_id);

} // namespace eros::server::pipeline::life_choice
