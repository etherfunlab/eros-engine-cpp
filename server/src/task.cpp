// SPDX-License-Identifier: MIT
#include "task.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/experimental/cancellation_condition.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <exception>
#include <format>
#include <iostream>
#include <string>
#include <utility>

namespace eros::server {

namespace asio = boost::asio;

namespace {

asio::awaitable<void> contained(asio::awaitable<void> task) {
  std::string message;
  try {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await std::move(task);
    co_return;
  } catch (const std::exception& e) {
    message = e.what();
  } catch (...) {
    message = "Box<dyn Any>";
  }
  std::cerr << std::format("a spawned task panicked:\n{}\n", message) << std::flush;
}

} // namespace

void spawn(const asio::any_io_executor& executor, asio::awaitable<void> task) {
  // A connection's own strand is not this task's: the task would wait on that connection's work.
  const auto* const strand = executor.target<asio::strand<asio::any_io_executor>>();
  const asio::any_io_executor inner =
      strand == nullptr ? executor : asio::any_io_executor(strand->get_inner_executor());
  asio::co_spawn(asio::make_strand(inner), contained(std::move(task)), asio::detached);
}

asio::awaitable<void> join(asio::awaitable<void> one, asio::awaitable<void> other) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const auto [order, thrown, other_thrown] =
      co_await asio::experimental::make_parallel_group(
          asio::co_spawn(executor, std::move(one), asio::deferred),
          asio::co_spawn(executor, std::move(other), asio::deferred))
          .async_wait(asio::experimental::wait_for_one_error(), asio::use_awaitable);
  // The half that was cancelled ends later, with an exception of its own.
  if (thrown && (order[0] == 0 || !other_thrown)) {
    std::rethrow_exception(thrown);
  }
  if (other_thrown) {
    std::rethrow_exception(other_thrown);
  }
}

} // namespace eros::server
