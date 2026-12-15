// SPDX-License-Identifier: MIT
#include "cli.hpp"

#include "eros/store/options.hpp"

#include <csignal>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

// The process environment as `parse_url` reads it, with `PGHOSTADDR` taken out of the process.
//
// sqlx reads `PGHOSTADDR` as the host a URL leaves out. libpq reads it too, and then connects to
// that address whatever host the URL names, a socket directory included. The variable is removed
// here, before any thread starts, and the lookup still answers with the value it had.
eros::store::EnvLookup environment_without_hostaddr() {
  eros::store::EnvLookup process = eros::store::process_environment();
  std::optional<std::string> hostaddr = process("PGHOSTADDR");
  unsetenv("PGHOSTADDR");
  return [process = std::move(process), hostaddr = std::move(hostaddr)](std::string_view name) {
    return name == "PGHOSTADDR" ? hostaddr : process(name);
  };
}

} // namespace

int main(int argc, char** argv) {
  // Rust's runtime ignores SIGPIPE, so upstream goes on when stdout has no reader.
  std::signal(SIGPIPE, SIG_IGN);
  // libpq reads variables that sqlx does not. Nothing may read the environment while they go, so
  // this runs before any thread exists.
  eros::store::clear_libpq_environment();
  try {
    const eros::store::EnvLookup env = environment_without_hostaddr();
    const std::span<char*> words(argv, static_cast<std::size_t>(argc));
    const std::vector<std::string_view> args(words.begin() + 1, words.end());
    return eros::server::run(args, std::cout, std::cerr, env);
  } catch (const std::exception& e) {
    std::cerr << "eros-engine-cpp: " << e.what() << '\n';
  } catch (...) {
    std::cerr << "eros-engine-cpp: unknown error\n";
  }
  return 1;
}
