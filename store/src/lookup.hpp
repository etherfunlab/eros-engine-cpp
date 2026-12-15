// SPDX-License-Identifier: MIT
#pragma once

// Host name lookups as tokio's `TcpStream::connect` makes them: std's `getaddrinfo` on a thread of
// its own, which a cancelled caller leaves to finish unattended.

#include "eros/store/error.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

#include <expected>
#include <functional>
#include <string>
#include <vector>

namespace eros::store::detail {

// The numeric addresses of a name, in the resolver's order, or the lookup's error.
using LookupResult = std::expected<std::vector<std::string>, Error>;

// std's `LookupHost`: `getaddrinfo` with any family, stream sockets and no flags.
LookupResult system_lookup(const std::string& host);

// std's `cvt_gai`: `failed to lookup address information: <gai_strerror>`, or for `EAI_SYSTEM`
// the system error `error_number`, as `io::Error` writes it.
Error lookup_error(int code, int error_number);

// `std::thread(body).detach()`: `body` on a thread of its own. It throws `std::system_error` when
// the system gives no thread.
void start_detached(std::function<void()> body);

// Runs `lookup` on a thread `start` starts, and answers its result on `executor`. A cancelled wait
// answers the cancellation error at once; the thread finishes on its own, and the context's
// shutdown waits for it. A thread that cannot be started answers the system's error as an `Io`
// error.
boost::asio::awaitable<LookupResult>
lookup_on_thread(boost::asio::any_io_executor executor, std::function<LookupResult()> lookup,
                 std::function<void(std::function<void()>)> start = start_detached);

} // namespace eros::store::detail
