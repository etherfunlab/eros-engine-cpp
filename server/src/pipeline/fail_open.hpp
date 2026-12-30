// SPDX-License-Identifier: MIT
#pragma once

// The reads and writes of a turn that never fail it: one that fails is logged as upstream logs it
// and the turn goes on. A turn whose client has left stops here, before it logs anything.

#include "cancelled.hpp"
#include "log.hpp"

#include "eros/store/error.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <expected>
#include <format>
#include <utility>

namespace eros::server::pipeline {

// What `read` gives, or `fallback` after the warning `stream: {what} failed: {error}`.
template <class T>
boost::asio::awaitable<T> read_or(boost::asio::awaitable<std::expected<T, store::Error>> read,
                                  const char* what, T fallback = {}) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  std::expected<T, store::Error> got = co_await std::move(read);
  throw_if_cancelled(co_await boost::asio::this_coro::cancellation_state);
  if (got) {
    co_return std::move(*got);
  }
  log::warn(log::kTarget,
            std::format("stream: {} failed: {}", what, store::to_string(got.error())));
  co_return fallback;
}

// Waits for `write`; the same warning when it failed.
inline boost::asio::awaitable<void>
write_or_warn(boost::asio::awaitable<std::expected<void, store::Error>> write, const char* what) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto written = co_await std::move(write);
  throw_if_cancelled(co_await boost::asio::this_coro::cancellation_state);
  if (!written) {
    log::warn(log::kTarget,
              std::format("stream: {} failed: {}", what, store::to_string(written.error())));
  }
}

} // namespace eros::server::pipeline
