// SPDX-License-Identifier: MIT
#include "cli.hpp"

#include "eros/server/build_info.hpp"
#include "eros/store/error.hpp"
#include "eros/store/migrate.hpp"
#include "eros/store/options.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/asio/this_coro.hpp>

#include <unistd.h>

#include <chrono>
#include <csignal>
#include <ctime>
#include <exception>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace eros::server {

namespace {

namespace asio = boost::asio;

constexpr std::string_view kUsage = "usage: eros-engine-cpp [--version|migrate]\n";

// Upstream's exit status for a command line it cannot run.
constexpr int kUsageError = 2;

// What Rust's `main` exits with when it returns `Err`.
constexpr int kFailed = 1;

// An `anyhow::Error`: the outermost context, then what it wraps, each of which is the `source()` of
// the one before.
struct Failure {
  std::string context;
  std::vector<std::string> causes;
};

// What Rust's `main` prints for `Err(error)`: `Error: ` and anyhow's `{:?}`. The causes follow a
// `Caused by:` line, indented, and numbered from 0 when there is more than one; the lines of a
// cause that has several line up under its first.
std::string render(const Failure& failure) {
  std::string text = "Error: " + failure.context;
  if (!failure.causes.empty()) {
    text += "\n\nCaused by:";
    const bool numbered = failure.causes.size() > 1;
    for (std::size_t n = 0; n < failure.causes.size(); ++n) {
      text += '\n';
      text += numbered ? std::format("{:>5}: ", n) : std::string("    ");
      for (const char c : failure.causes[n]) {
        text += c;
        if (c == '\n') {
          text += numbered ? "       " : "    ";
        }
      }
    }
  }
  text += '\n';
  return text;
}

// A `tracing::info!` line in `tracing_subscriber::fmt`'s default format, on stdout: an RFC 3339 UTC
// time in microseconds, the level padded to five, the target, the message.
void log_info(std::ostream& out, std::string_view message) {
  const auto now = std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
  const auto whole = std::chrono::floor<std::chrono::seconds>(now);
  const std::time_t seconds = std::chrono::system_clock::to_time_t(whole);
  std::tm utc{};
  gmtime_r(&seconds, &utc);
  out << std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:06}Z  INFO eros_engine_cpp: {}\n",
                     utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min,
                     utc.tm_sec, (now - whole).count(), message)
      << std::flush;
}

// `run_migrations` after it has the database URL.
asio::awaitable<std::optional<Failure>> run_migrations(store::ConnectOptions options,
                                                       std::ostream* out) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  auto pool = co_await store::build(executor, std::move(options));
  if (!pool) {
    co_return Failure{
        .context = "failed to connect to DATABASE_URL",
        .causes = store::error_chain(pool.error()),
    };
  }
  log_info(*out, "running migrations…");
  auto migrated = co_await store::migrate(*pool);
  if (!migrated) {
    co_return Failure{.context = "migrate failed", .causes = store::error_chain(migrated.error())};
  }
  log_info(*out, "migrations applied");
  co_return std::nullopt;
}

// Upstream installs no signal handler, so SIGINT and SIGTERM end it by their default action. The
// files `parse_url` wrote for PEM text would outlive it; remove them, then die the same way.
void die_by(int number) {
  store::remove_pem_files();
  std::signal(number, SIG_DFL);
  std::raise(number);
}

// Whether the process started with `number` ignored, as a script's background job does; upstream
// goes on then, and so must this.
bool is_ignored(int number) {
  struct sigaction current{};
  return sigaction(number, nullptr, &current) == 0 && current.sa_handler == SIG_IGN;
}

// Runs the handler of a signal `signals` has already caught, which ends the process by it. The
// command may return before the context has run, or after it has stopped with the handler still
// queued; the signal would be lost otherwise, where upstream dies by it.
void handle_caught_signal(asio::io_context& io) {
  io.restart();
  io.poll();
}

// Upstream's `run_migrations`.
int migrate_command(std::ostream& out, std::ostream& err, const store::EnvLookup& env) {
  const auto database_url = env("DATABASE_URL");
  if (!database_url) {
    // `std::env::var`'s `VarError::NotPresent`.
    err << render(
        {.context = "DATABASE_URL is required", .causes = {"environment variable not found"}});
    return kFailed;
  }

  asio::io_context io;
  // Watched before anything is written that must not outlive the process, and until the work is
  // done: a pending wait keeps the context running.
  asio::signal_set signals(io);
  // As PID 1 upstream never dies of these (the kernel drops them), and the container tidies up.
  const bool pid_one = getpid() == 1;
  for (const int number : {SIGINT, SIGTERM}) {
    if (!pid_one && !is_ignored(number)) {
      signals.add(number);
    }
  }
  signals.async_wait([](const boost::system::error_code& ec, int number) {
    if (!ec) {
      die_by(number);
    }
  });

  auto options = store::parse_url(*database_url, env);
  if (!options) {
    handle_caught_signal(io);
    err << render({
        .context = "failed to connect to DATABASE_URL",
        .causes = store::error_chain(options.error()),
    });
    return kFailed;
  }

  // Done once `run_migrations` has finished and its pool is gone. What the pool still has running,
  // such as the ping that takes the last connection back, is dropped with the context, as
  // upstream's runtime drops its tasks when `main` returns. The signal wait stays: a signal caught
  // until the command returns is still handled.
  std::optional<Failure> failure;
  std::exception_ptr thrown;
  asio::co_spawn(io, run_migrations(std::move(*options), &out),
                 [&](const std::exception_ptr& error, std::optional<Failure> result) {
                   thrown = error;
                   failure = std::move(result);
                   io.stop();
                 });
  io.run();
  handle_caught_signal(io);
  if (thrown) {
    std::rethrow_exception(thrown);
  }
  if (failure) {
    err << render(*failure);
    return kFailed;
  }
  return 0;
}

} // namespace

int run(std::span<const std::string_view> args, std::ostream& out, std::ostream& err,
        const store::EnvLookup& env) {
  if (args.size() == 1 && args[0] == "--version") {
    out << std::format("eros-engine-cpp {} (eros-engine {})\n", build_info::kVersion,
                       build_info::kUpstreamTag);
    return 0;
  }
  // Upstream ignores what follows the subcommand.
  if (!args.empty() && args[0] == "migrate") {
    return migrate_command(out, err, env);
  }
  if (!args.empty() && args[0] != "--version") {
    err << "unknown subcommand: " << args[0] << '\n';
  }
  err << kUsage;
  return kUsageError;
}

} // namespace eros::server
