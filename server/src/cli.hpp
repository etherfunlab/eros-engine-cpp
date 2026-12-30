// SPDX-License-Identifier: MIT
#pragma once

#include "eros/store/options.hpp"

#include <ostream>
#include <span>
#include <string_view>

namespace eros::server {

// Runs the command line `args`, without the program name, and returns the process exit status.
// `env` answers for the environment variables the subcommands read: `RUST_LOG`, the configuration
// `serve` reads, `DATABASE_URL` and the `PG*` variables behind it. Log lines go to `out`, as
// upstream's go to stdout. A signal that ends the process while a subcommand runs ends it by its
// default action, after the files it wrote for PEM text are removed.
int run(std::span<const std::string_view> args, std::ostream& out, std::ostream& err,
        const store::EnvLookup& env);

} // namespace eros::server
