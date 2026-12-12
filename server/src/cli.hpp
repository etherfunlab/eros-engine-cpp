// SPDX-License-Identifier: MIT
#pragma once

#include <ostream>
#include <span>
#include <string_view>

namespace eros::server {

// Runs the command line `args`, without the program name, and returns the process exit status.
int run(std::span<const std::string_view> args, std::ostream& out, std::ostream& err);

} // namespace eros::server
