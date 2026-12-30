// SPDX-License-Identifier: MIT
#pragma once

// Where a dropped future goes no further upstream, a cancelled coroutine here must be made to stop.

#include <boost/asio/cancellation_state.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/error.hpp>
#include <boost/system/system_error.hpp>

namespace eros::server {

// Throws `operation_aborted` when the calling coroutine has been cancelled:
//
//     auto stored = co_await repo::insert(...);
//     throw_if_cancelled(co_await asio::this_coro::cancellation_state);
//
// A cancelled store or provider call may return an error like any other, and the code that handles
// it would go on: log a failure upstream never sees, send a frame, `spawn` a task. Every coroutine
// that ends with its client (a handler, a producer of `sse.hpp`) calls this after each await that
// can fail, before it looks at the error.
//
// The state is a parameter, and this no coroutine, because Asio throws at a `co_await` of any
// coroutine once the caller is cancelled, but not at one of `this_coro::cancellation_state`.
inline void throw_if_cancelled(const boost::asio::cancellation_state& state) {
  if (state.cancelled() != boost::asio::cancellation_type::none) {
    throw boost::system::system_error(boost::asio::error::operation_aborted);
  }
}

} // namespace eros::server
