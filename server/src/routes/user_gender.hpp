// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `UserGender` of `routes/companion_stream.rs`, on its own so that the prompt library
// reads it without the routes.

#include <cstdint>

namespace eros::server::routes {

enum class UserGender : std::uint8_t { Male, Female };

} // namespace eros::server::routes
