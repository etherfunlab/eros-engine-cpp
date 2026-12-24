// SPDX-License-Identifier: MIT
#include "cli.hpp"
#include "config/dotenv.hpp"
#include "panic.hpp"

#include "eros/core/json_read.hpp"
#include "eros/store/options.hpp"

#include <csignal>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <span>
#include <string_view>
#include <vector>

int main(int argc, char** argv) {
  // Rust's runtime ignores SIGPIPE, so upstream goes on when stdout has no reader.
  std::signal(SIGPIPE, SIG_IGN);
  // Cargo builds every crate of upstream's executable with serde_json's `raw_value` feature.
  eros::core::json::set_raw_value_key_default(true);
  // `.env` first, so that its variables are taken with the rest; libpq must read no PG* variable of
  // its own. Nothing may read the environment while it changes, so this runs before any thread
  // exists.
  try {
    eros::server::config::load_dotenv();
    const eros::store::EnvLookup env = eros::store::take_environment();
    const std::span<char*> words(argv, static_cast<std::size_t>(argc));
    const std::vector<std::string_view> args(words.begin() + 1, words.end());
    return eros::server::run(args, std::cout, std::cerr, env);
  } catch (const eros::server::RustPanic& panic) {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): the panic leaves only this thread running.
    std::cerr << eros::server::panic_report(panic, eros::server::current_os_thread_id(),
                                            std::getenv("RUST_BACKTRACE"));
    return eros::server::kPanicExitStatus;
  } catch (const std::exception& e) {
    std::cerr << "eros-engine-cpp: " << e.what() << '\n';
  } catch (...) {
    std::cerr << "eros-engine-cpp: unknown error\n";
  }
  return 1;
}
