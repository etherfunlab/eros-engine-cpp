// SPDX-License-Identifier: MIT
#include "lookup.hpp"

#include "eros/store/error.hpp"
#include "support/test_database.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>
#include <netdb.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

namespace asio = boost::asio;
using namespace eros::store;
using eros::store::detail::lookup_error;
using eros::store::detail::lookup_on_thread;
using eros::store::detail::LookupResult;
using eros::store::detail::system_lookup;
using eros::store::testing::run;
using namespace std::chrono_literals;

namespace {

// A lookup that answers `127.0.0.1` after `delay`, and counts itself finished.
std::function<LookupResult()> slow_lookup(std::chrono::milliseconds delay,
                                          const std::shared_ptr<std::atomic<int>>& finished) {
  return [delay, finished] {
    std::this_thread::sleep_for(delay);
    ++*finished;
    return LookupResult{std::vector<std::string>{"127.0.0.1"}};
  };
}

// `lookup` on its own thread, cancelled after `after`; the time it took to come back.
asio::awaitable<std::pair<LookupResult, std::chrono::steady_clock::duration>>
cancelled_lookup(std::function<LookupResult()> lookup, std::chrono::milliseconds after) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const auto started = std::chrono::steady_clock::now();
  auto [thrown, found] =
      co_await asio::co_spawn(executor, lookup_on_thread(executor, std::move(lookup)),
                              asio::cancel_after(after, asio::as_tuple(asio::use_awaitable)));
  if (thrown) {
    std::rethrow_exception(thrown);
  }
  co_return std::pair{std::move(found), std::chrono::steady_clock::now() - started};
}

asio::awaitable<LookupResult> plain_lookup(std::function<LookupResult()> lookup) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  co_return co_await lookup_on_thread(executor, std::move(lookup));
}

} // namespace

TEST_CASE("lookup::answers") {
  asio::io_context io;
  auto finished = std::make_shared<std::atomic<int>>(0);
  const auto found = run(io, plain_lookup(slow_lookup(10ms, finished)));
  REQUIRE(found.has_value());
  CHECK(found.value_or(std::vector<std::string>{}) == std::vector<std::string>{"127.0.0.1"});
}

TEST_CASE("lookup::cancel_returns_at_once") {
  // tokio drops the future and leaves the blocking lookup to finish on its own.
  asio::io_context io;
  auto finished = std::make_shared<std::atomic<int>>(0);
  const auto [found, took] = run(io, cancelled_lookup(slow_lookup(1s, finished), 100ms));
  REQUIRE(!found.has_value());
  CHECK(found.error().kind == ErrorKind::Io);
  CHECK(took < 300ms);
  // `run` waits for every operation, the abandoned lookup's thread included.
  CHECK(*finished == 1);
}

TEST_CASE("lookup::lookups_do_not_queue") {
  // Each lookup has a thread of its own: one stuck lookup holds up no other.
  asio::io_context io;
  auto finished = std::make_shared<std::atomic<int>>(0);
  asio::co_spawn(io, plain_lookup(slow_lookup(2s, finished)), asio::detached);
  const auto started = std::chrono::steady_clock::now();
  std::optional<std::chrono::steady_clock::duration> second;
  asio::co_spawn(io, plain_lookup(slow_lookup(10ms, finished)),
                 [&second, started](const std::exception_ptr&, const LookupResult&) {
                   second = std::chrono::steady_clock::now() - started;
                 });
  io.run();
  REQUIRE(second.has_value());
  CHECK(second.value_or(0s) < 500ms);
}

TEST_CASE("lookup::shutdown_with_a_lookup_in_flight") {
  // The context's destruction waits for the lookup's thread, which then touches nothing of it.
  auto finished = std::make_shared<std::atomic<int>>(0);
  const auto started = std::chrono::steady_clock::now();
  {
    asio::io_context io;
    asio::co_spawn(io, plain_lookup(slow_lookup(300ms, finished)), asio::detached);
    io.run_for(50ms);
    CHECK(!io.stopped());
  }
  CHECK(*finished == 1);
  CHECK(std::chrono::steady_clock::now() - started < 2s);
}

// tokio's blocking pool reports a thread it cannot spawn; here it is the system's error, as an
// `io::Error`, and the context's shutdown does not wait for the thread that never ran.
TEST_CASE("lookup::thread_not_started") {
  auto finished = std::make_shared<std::atomic<int>>(0);
  const auto refuse = [](const std::function<void()>& /*body*/) {
    throw std::system_error(EAGAIN, std::generic_category());
  };
  const auto started = std::chrono::steady_clock::now();
  {
    asio::io_context io;
    const auto found =
        run(io,
            [](std::function<LookupResult()> lookup,
               std::function<void(std::function<void()>)> start) -> asio::awaitable<LookupResult> {
              // The analyzer does not model the coroutine frame, so Boost's awaitable machinery
              // reads as uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
              const auto executor = co_await asio::this_coro::executor;
              co_return co_await lookup_on_thread(executor, std::move(lookup), std::move(start));
            }(slow_lookup(10ms, finished), refuse));
    REQUIRE(!found.has_value());
    CHECK(found.error().kind == ErrorKind::Io);
    CHECK(found.error().message ==
          std::generic_category().message(EAGAIN) + " (os error " + std::to_string(EAGAIN) + ")");
  }
  CHECK(*finished == 0);
  CHECK(std::chrono::steady_clock::now() - started < 2s);
}

TEST_CASE("lookup::system_lookup") {
  const auto found = system_lookup("localhost");
  REQUIRE(found.has_value());
  const auto addresses = found.value_or(std::vector<std::string>{});
  CHECK(!addresses.empty());
  CHECK(std::ranges::all_of(addresses, [](const std::string& address) {
    return address == "127.0.0.1" || address == "::1";
  }));
}

TEST_CASE("lookup::error_text") {
  // std's `cvt_gai`: `gai_strerror` of the code, or the system error for `EAI_SYSTEM`.
  const auto gai = [](int code) {
    return "failed to lookup address information: " + std::string(gai_strerror(code));
  };
  CHECK(lookup_error(EAI_NONAME, 0).kind == ErrorKind::Io);
  CHECK(lookup_error(EAI_NONAME, 0).message == gai(EAI_NONAME));
  CHECK(lookup_error(EAI_AGAIN, 0).message == gai(EAI_AGAIN));
#ifdef EAI_NODATA
  CHECK(lookup_error(EAI_NODATA, 0).message == gai(EAI_NODATA));
#endif
  CHECK(lookup_error(EAI_SYSTEM, EMFILE).message ==
        std::generic_category().message(EMFILE) + " (os error " + std::to_string(EMFILE) + ")");
}
