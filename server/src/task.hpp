// SPDX-License-Identifier: MIT
#pragma once

// `tokio::spawn` of a task nothing awaits.

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

namespace eros::server {

// Runs `task` on a strand of its own over the context `executor` serves, whether or not whoever
// asked for it is still there. A task that throws ends alone, as a panicking one does upstream: the
// message goes to stderr, as Rust's panic hook writes it.
void spawn(const boost::asio::any_io_executor& executor, boost::asio::awaitable<void> task);

} // namespace eros::server
