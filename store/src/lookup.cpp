// SPDX-License-Identifier: MIT
#include "lookup.hpp"

#include "eros/store/error.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/execution/context.hpp>
#include <boost/asio/execution/outstanding_work.hpp>
#include <boost/asio/execution_context.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/asio/prefer.hpp>
#include <boost/asio/query.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/error_code.hpp>

#include <netdb.h>
#include <sys/socket.h>

#include <array>
#include <cerrno>
#include <condition_variable>
#include <cstddef>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace eros::store::detail {

namespace asio = boost::asio;

namespace {

// An operating-system error as Rust's `io::Error` writes it: `<message> (os error <code>)`.
std::string os_error_text(int code) {
  std::string text = std::generic_category().message(code);
  text += " (os error ";
  text += std::to_string(code);
  text += ')';
  return text;
}

// The lookup threads of one execution context still running. The context's shutdown, which its
// destructor runs, waits for them, as tokio's runtime waits for its blocking threads: a thread
// delivers through the context, so the context must outlive it even after `stop()`. Registered
// after the channel service, so that its shutdown comes before that of every service a thread
// touches.
class LookupThreads final : public asio::execution_context::service {
public:
  explicit LookupThreads(asio::execution_context& context) : service(context) {}

  // Every `use_service` of the class finds the one instance of its context through this. Its
  // constructor is empty, but not declared `noexcept`.
  // NOLINTNEXTLINE(bugprone-throwing-static-initialization)
  static inline asio::execution_context::id id;

  void started() {
    const std::scoped_lock lock{mutex_};
    ++running_;
  }

  // The last the thread does with the context: after this, the context may be gone.
  void finished() {
    const std::scoped_lock lock{mutex_};
    --running_;
    done_.notify_all();
  }

private:
  void shutdown() override {
    std::unique_lock lock{mutex_};
    done_.wait(lock, [this] { return running_ == 0; });
  }

  std::mutex mutex_;
  std::condition_variable done_;
  std::size_t running_ = 0;
};

} // namespace

LookupResult system_lookup(const std::string& host) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* found = nullptr;
  const int code = ::getaddrinfo(host.c_str(), nullptr, &hints, &found);
  if (code != 0) {
    return std::unexpected(lookup_error(code, errno));
  }
  std::vector<std::string> addresses;
  for (const addrinfo* entry = found; entry != nullptr; entry = entry->ai_next) {
    std::array<char, NI_MAXHOST> address{};
    if (::getnameinfo(entry->ai_addr, entry->ai_addrlen, address.data(), address.size(), nullptr, 0,
                      NI_NUMERICHOST) == 0) {
      addresses.emplace_back(address.data());
    }
  }
  ::freeaddrinfo(found);
  return addresses;
}

Error lookup_error(int code, int error_number) {
  if (code == EAI_SYSTEM) {
    return Error{.kind = ErrorKind::Io, .message = os_error_text(error_number)};
  }
  return Error{
      .kind = ErrorKind::Io,
      .message = std::string("failed to lookup address information: ") + ::gai_strerror(code),
  };
}

void start_detached(std::function<void()> body) { std::thread(std::move(body)).detach(); }

asio::awaitable<LookupResult> lookup_on_thread(asio::any_io_executor executor,
                                               std::function<LookupResult()> lookup,
                                               std::function<void(std::function<void()>)> start) {
  using Channel =
      asio::experimental::concurrent_channel<void(boost::system::error_code, LookupResult)>;
  auto channel = std::make_shared<Channel>(executor, 1);
  auto& threads = asio::use_service<LookupThreads>(asio::query(executor, asio::execution::context));
  // Counted before the thread exists, so that no shutdown misses it; uncounted if it never does.
  threads.started();
  std::optional<Error> not_started;
  try {
    start([channel, work = asio::prefer(executor, asio::execution::outstanding_work_t::tracked),
           lookup = std::move(lookup), &threads] mutable {
      std::ignore = channel->try_send(boost::system::error_code{}, lookup());
      // The lookup may hold what belongs to the context, as the channel and the executor do: let
      // go of all three before the context may stop. Releasing the tracked executor releases the
      // work too, after a strand's own state.
      lookup = nullptr;
      channel = nullptr;
      work = asio::any_io_executor{};
      threads.finished();
    });
  } catch (const std::system_error& error) {
    threads.finished();
    not_started = Error{.kind = ErrorKind::Io, .message = os_error_text(error.code().value())};
  } catch (...) {
    threads.finished();
    throw;
  }
  if (not_started) {
    co_return std::unexpected(std::move(*not_started));
  }
  auto [error, found] = co_await channel->async_receive(asio::as_tuple(asio::use_awaitable));
  // A cancellation recorded after the answer arrived counts too: Asio would throw it at the
  // caller's next `co_await`.
  const auto cancellation = co_await asio::this_coro::cancellation_state;
  if (error || cancellation.cancelled() != asio::cancellation_type::none) {
    co_return std::unexpected(Error{.kind = ErrorKind::Io, .message = os_error_text(ECANCELED)});
  }
  co_return std::move(found);
}

} // namespace eros::store::detail
