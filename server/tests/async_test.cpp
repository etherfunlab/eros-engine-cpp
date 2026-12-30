// SPDX-License-Identifier: MIT
// The sweepers' primitives and `AbortOnDrop`, each under a context that several threads run.

#include "abort_on_drop.hpp"
#include "pipeline/interval.hpp"
#include "pipeline/notify.hpp"
#include "pipeline/semaphore.hpp"
#include "timeout.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/system/system_error.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <future>
#include <optional>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
using eros::server::AbortOnDrop;
using eros::server::timeout;
using eros::server::pipeline::Interval;
using eros::server::pipeline::Notify;
using eros::server::pipeline::Semaphore;
using namespace asio::experimental::awaitable_operators;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr std::size_t kThreads = 4;

// What `task` returns, run on a strand of `pool`; a task that takes ten seconds throws.
template <class T> T run(asio::thread_pool& pool, asio::awaitable<T> task) {
  std::future<T> done = asio::co_spawn(asio::make_strand(pool), std::move(task), asio::use_future);
  if (done.wait_for(10s) != std::future_status::ready) {
    pool.stop();
    throw std::runtime_error("the task hangs");
  }
  return done.get();
}

asio::awaitable<void> sleep(Clock::duration wait) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  asio::steady_timer timer(co_await asio::this_coro::executor, wait);
  co_await timer.async_wait(asio::use_awaitable);
}

// Whether `wait` was still out after 20 ms, and so cancelled.
asio::awaitable<bool> times_out(asio::awaitable<void> wait) {
  const auto first = co_await (std::move(wait) || sleep(20ms));
  co_return first.index() == 1;
}

} // namespace

TEST_CASE("interval::first tick at once, a late one delays the next") {
  asio::thread_pool pool(kThreads);
  const auto ticks = run(pool, [] -> asio::awaitable<std::vector<Clock::duration>> {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `sleep`.
    Interval interval(co_await asio::this_coro::executor, 200ms);
    const auto start = Clock::now();
    std::vector<Clock::duration> at;
    co_await interval.tick();
    at.push_back(Clock::now() - start);
    co_await interval.tick();
    at.push_back(Clock::now() - start);
    // Due at 400 ms, taken at about 700: the next is due at 900, not at 800.
    co_await sleep(500ms);
    co_await interval.tick();
    at.push_back(Clock::now() - start);
    co_await interval.tick();
    at.push_back(Clock::now() - start);
    co_return at;
  }());
  REQUIRE(ticks.size() == 4);
  CHECK(ticks[0] < 150ms);
  CHECK(ticks[1] >= 190ms);
  CHECK(ticks[2] >= 690ms);
  CHECK(ticks[3] - ticks[2] >= 190ms);
}

TEST_CASE("interval::a cancelled wait takes no tick") {
  asio::thread_pool pool(kThreads);
  const auto after = run(pool, [] -> asio::awaitable<Clock::duration> {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `sleep`.
    Interval interval(co_await asio::this_coro::executor, 500ms);
    co_await interval.tick();
    const auto start = Clock::now();
    if (!co_await times_out(interval.tick())) {
      throw std::logic_error("ticked early");
    }
    co_await interval.tick();
    co_return Clock::now() - start;
  }());
  CHECK(after >= 490ms);
  CHECK(after < 990ms);
}

TEST_CASE("interval::a period the clock cannot hold is a long one") {
  asio::thread_pool pool(kThreads);
  using Seconds = std::chrono::duration<std::uint64_t>;
  for (const Seconds period : {Seconds{9'999'999'999}, Seconds::max()}) {
    CHECK(run(pool, [](Seconds period) -> asio::awaitable<bool> {
      // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `sleep`.
      Interval interval(co_await asio::this_coro::executor, period);
      co_await interval.tick();
      co_return co_await times_out(interval.tick());
    }(period)));
  }
}

TEST_CASE("notify::keeps one permit") {
  asio::thread_pool pool(kThreads);
  Notify notify(pool.get_executor());
  notify.notify_one();
  notify.notify_one();
  run(pool, notify.notified());
  CHECK(run(pool, times_out(notify.notified())));
  // A cancelled wait leaves the next wake to the next waiter.
  notify.notify_one();
  CHECK_FALSE(run(pool, times_out(notify.notified())));
}

// The queue worker's loop: a wake that comes while it works, from any thread, runs it once more.
TEST_CASE("notify::no wake is lost between threads") {
  asio::thread_pool pool(kThreads);
  Notify notify(pool.get_executor());
  constexpr int kJobs = 2000;
  std::atomic<int> queued = 0;
  for (int i = 0; i < kJobs; ++i) {
    asio::post(pool, [&] {
      ++queued;
      notify.notify_one();
    });
  }
  const int done = run(pool, [](Notify& notify, std::atomic<int>& queued) -> asio::awaitable<int> {
    // An hour's tick: only wakes end the wait, after the first.
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `sleep`.
    Interval interval(co_await asio::this_coro::executor, 1h);
    int done = 0;
    while (done < kJobs) {
      co_await (interval.tick() || notify.notified());
      done += queued.exchange(0);
    }
    co_return done;
  }(notify, queued));
  CHECK(done == kJobs);
  pool.join();
}

TEST_CASE("semaphore::holds to its count across strands") {
  asio::thread_pool pool(kThreads);
  Semaphore semaphore(pool.get_executor(), 3);
  std::atomic<int> held = 0;
  std::atomic<int> most = 0;
  constexpr std::size_t kTasks = 200;
  std::vector<std::future<void>> tasks;
  tasks.reserve(kTasks);
  for (std::size_t i = 0; i < kTasks; ++i) {
    tasks.push_back(asio::co_spawn(
        asio::make_strand(pool),
        [](Semaphore& semaphore, std::atomic<int>& held,
           std::atomic<int>& most) -> asio::awaitable<void> {
          const auto permit = co_await semaphore.acquire();
          const int now = ++held;
          int seen = most;
          while (seen < now && !most.compare_exchange_weak(seen, now)) {
          }
          co_await sleep(1ms);
          --held;
        }(semaphore, held, most),
        asio::use_future));
  }
  for (std::future<void>& task : tasks) {
    REQUIRE(task.wait_for(10s) == std::future_status::ready);
    task.get();
  }
  CHECK(most == 3);
  CHECK(held == 0);
}

TEST_CASE("semaphore::a permit comes back when it is dropped") {
  asio::thread_pool pool(kThreads);
  std::optional<Semaphore> semaphore(std::in_place, pool.get_executor(), 1);
  auto first = semaphore->try_acquire();
  REQUIRE(first);
  CHECK_FALSE(semaphore->try_acquire());

  // A cancelled wait takes nothing.
  CHECK_THROWS_AS(run(pool,
                      [](Semaphore& semaphore) -> asio::awaitable<void> {
                        const auto permit =
                            co_await timeout<Semaphore::Permit>(20ms, semaphore.acquire());
                        if (!permit) {
                          throw boost::system::system_error(asio::error::timed_out);
                        }
                      }(*semaphore)),
                  boost::system::system_error);
  first.reset();
  auto again = semaphore->try_acquire();
  REQUIRE(again);
  CHECK_FALSE(semaphore->try_acquire());

  // Assigning over a permit gives it back; the one moved from holds none.
  Semaphore::Permit kept;
  kept = std::move(again).value_or(Semaphore::Permit());
  again.reset();
  CHECK_FALSE(semaphore->try_acquire());
  kept = Semaphore::Permit();
  auto last = semaphore->try_acquire();
  CHECK(last);
  // A permit may outlive its semaphore.
  semaphore.reset();
  last.reset();

  CHECK_FALSE(Semaphore(pool.get_executor(), 0).try_acquire());
}

TEST_CASE("semaphore::waiters are served in the order they came") {
  asio::io_context io;
  Semaphore semaphore(io.get_executor(), 1);
  auto first = semaphore.try_acquire();
  REQUIRE(first);
  std::vector<int> order;
  std::vector<Semaphore::Permit> permits;
  for (int i = 1; i <= 3; ++i) {
    asio::co_spawn(io, semaphore.acquire(),
                   [&, i](const std::exception_ptr& /*none*/, Semaphore::Permit permit) {
                     order.push_back(i);
                     permits.push_back(std::move(permit));
                   });
  }
  io.poll();
  CHECK(order.empty());
  first.reset();
  for (int i = 1; i <= 3; ++i) {
    io.restart();
    io.poll();
    CHECK(order.size() == static_cast<std::size_t>(i));
    // One that comes now is behind the others.
    CHECK_FALSE(semaphore.try_acquire());
    permits.clear();
  }
  CHECK(order == std::vector{1, 2, 3});
  CHECK(semaphore.try_acquire());
}

// The waiter is cancelled between the permit's coming and its own waking.
TEST_CASE("semaphore::a permit granted to a cancelled waiter is not lost") {
  asio::io_context io;
  Semaphore semaphore(io.get_executor(), 1);
  auto first = semaphore.try_acquire();
  asio::cancellation_signal cancel;
  bool ended = false;
  asio::co_spawn(
      io,
      [](Semaphore& semaphore) -> asio::awaitable<void> {
        const auto permit = co_await semaphore.acquire();
        co_await sleep(1h);
      }(semaphore),
      asio::bind_cancellation_slot(
          cancel.slot(), [&](const std::exception_ptr& thrown) { ended = thrown != nullptr; }));
  io.poll();
  first.reset();
  cancel.emit(asio::cancellation_type::terminal);
  io.restart();
  io.poll();
  CHECK(ended);
  CHECK(semaphore.try_acquire());
}

TEST_CASE("abort_on_drop::ends its task with its owner and not before") {
  asio::thread_pool pool(kThreads);
  std::atomic<int> finished = 0;
  const auto task = [&finished](Clock::duration wait) -> asio::awaitable<int> {
    co_await sleep(wait);
    co_return ++finished;
  };

  SECTION("joined while it runs, and after it") {
    const auto both = [&task](Clock::duration wait) -> asio::awaitable<int> {
      // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `sleep`.
      AbortOnDrop<int> early(co_await asio::this_coro::executor, task(wait));
      co_await sleep(30ms);
      const auto result = co_await early.join();
      co_return result.value_or(-1);
    };
    CHECK(run(pool, both(100ms)) == 1);
    CHECK(run(pool, both(1ms)) == 2);
  }
  SECTION("what it throws is handed over") {
    CHECK_FALSE(run(pool, [] -> asio::awaitable<bool> {
      const auto throws = [] -> asio::awaitable<int> {
        co_await sleep(1ms);
        throw std::runtime_error("boom");
      };
      // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `sleep`.
      AbortOnDrop<int> early(co_await asio::this_coro::executor, throws());
      const auto result = co_await early.join();
      co_return result.has_value();
    }()));
  }
  SECTION("dropped before the join") {
    run(pool, [](auto task) -> asio::awaitable<void> {
      // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `sleep`.
      const AbortOnDrop<int> early(co_await asio::this_coro::executor, task(100ms));
      co_await sleep(20ms);
    }(task));
    run(pool, sleep(200ms));
    CHECK(finished == 0);
  }
  SECTION("its owner cancelled inside the join") {
    const auto owner = [&task] -> asio::awaitable<int> {
      // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `sleep`.
      AbortOnDrop<int> early(co_await asio::this_coro::executor, task(100ms));
      const auto result = co_await early.join();
      co_return result.value_or(-1);
    };
    CHECK(run(pool, timeout(20ms, owner())) == std::nullopt);
    run(pool, sleep(200ms));
    CHECK(finished == 0);
  }
  SECTION("moved, it has one owner") {
    const auto owner = [&task] -> asio::awaitable<int> {
      std::optional<AbortOnDrop<int>> kept;
      {
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `sleep`.
        AbortOnDrop<int> early(co_await asio::this_coro::executor, task(50ms));
        kept.emplace(std::move(early));
      }
      const auto result = co_await kept->join();
      co_return result.value_or(-1);
    };
    CHECK(run(pool, owner()) == 1);
  }
}

TEST_CASE("abort_on_drop::a context may end under it") {
  asio::io_context io;
  asio::co_spawn(
      asio::make_strand(io),
      [] -> asio::awaitable<void> {
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `sleep`.
        AbortOnDrop<int> early(co_await asio::this_coro::executor, [] -> asio::awaitable<int> {
          co_await sleep(1h);
          co_return 1;
        }());
        std::ignore = co_await early.join();
      }(),
      asio::detached);
  io.run_for(20ms);
  CHECK_FALSE(io.stopped());
}
