// SPDX-License-Identifier: MIT
#pragma once

// `tokio::time::timeout`: `task` bounded in time.

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/system_error.hpp>

#include <chrono>
#include <exception>
#include <optional>
#include <utility>

namespace eros::server {

namespace detail {

// `task`'s value, or none when it was cancelled before it finished.
template <class T>
boost::asio::awaitable<std::optional<T>> until_cancelled(boost::asio::awaitable<T> task) {
  std::optional<T> out;
  std::exception_ptr failed;
  try {
    out.emplace(co_await std::move(task));
  } catch (...) {
    failed = std::current_exception();
  }
  const auto cancellation = co_await boost::asio::this_coro::cancellation_state;
  if (cancellation.cancelled() != boost::asio::cancellation_type::none) {
    co_return std::nullopt;
  }
  if (failed) {
    std::rethrow_exception(failed);
  }
  co_return out;
}

} // namespace detail

// What `task` returns, or none once `limit` has passed; the task is then cancelled and has
// unwound. A cancelled caller throws `operation_aborted`. The caller runs on a strand, where
// `cancel_after`'s timer and the task cannot meet.
template <class T>
boost::asio::awaitable<std::optional<T>> timeout(std::chrono::steady_clock::duration limit,
                                                 boost::asio::awaitable<T> task) {
  namespace asio = boost::asio;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto strand = co_await asio::this_coro::executor;
  auto [thrown, done] =
      co_await asio::co_spawn(strand, detail::until_cancelled(std::move(task)),
                              asio::cancel_after(limit, asio::as_tuple(asio::use_awaitable)));
  const auto cancellation = co_await asio::this_coro::cancellation_state;
  if (cancellation.cancelled() != asio::cancellation_type::none) {
    throw boost::system::system_error(asio::error::operation_aborted);
  }
  if (thrown) {
    std::rethrow_exception(thrown);
  }
  co_return std::move(done);
}

} // namespace eros::server
