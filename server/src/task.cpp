// SPDX-License-Identifier: MIT
#include "task.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/strand.hpp>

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

} // namespace eros::server
