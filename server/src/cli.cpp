// SPDX-License-Identifier: MIT
#include "cli.hpp"

#include "eros/server/build_info.hpp"

#include <format>

namespace eros::server {

namespace {

constexpr std::string_view kUsage = "usage: eros-engine-cpp --version\n";

// Upstream's exit status for a command line it cannot run.
constexpr int kUsageError = 2;

} // namespace

int run(std::span<const std::string_view> args, std::ostream& out, std::ostream& err) {
  if (args.size() == 1 && args[0] == "--version") {
    out << std::format("eros-engine-cpp {} (eros-engine {})\n", build_info::kVersion,
                       build_info::kUpstreamTag);
    return 0;
  }
  if (!args.empty() && args[0] != "--version") {
    err << "unknown subcommand: " << args[0] << '\n';
  }
  err << kUsage;
  return kUsageError;
}

} // namespace eros::server
