// SPDX-License-Identifier: MIT
#pragma once

// `tokio::spawn` of a task nothing awaits, and `tokio::join!` of two halves of one.

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

namespace eros::server {

// Runs `task` on a strand of its own over the context `executor` serves, whether or not whoever
// asked for it is still there. A task that throws ends alone, as a panicking one does upstream: the
// message goes to stderr, as Rust's panic hook writes it.
void spawn(const boost::asio::any_io_executor& executor, boost::asio::awaitable<void> task);

// Runs both side by side and ends once both have. When one throws, the other is cancelled and the
// exception thrown first is the one that leaves, as a panic in either half of a `join!` does.
boost::asio::awaitable<void> join(boost::asio::awaitable<void> one,
                                  boost::asio::awaitable<void> other);

} // namespace eros::server
