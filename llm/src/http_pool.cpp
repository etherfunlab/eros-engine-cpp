// SPDX-License-Identifier: MIT
// hyper-util 0.1.20's connection pool as reqwest uses it for HTTP/1.1: idle connections by origin,
// the most recently used first, none reused once idle longer than the pool idle timeout or once
// the peer has closed it.

#include "http_client_internal.hpp"

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/socket_base.hpp>
#include <boost/system/error_code.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/bio.h>
#include <openssl/ssl.h>
#include <poll.h>
#include <sys/socket.h>

namespace eros::llm::http::detail {

namespace {

constexpr int KEEPALIVE_SECS = 15;
constexpr int KEEPALIVE_PROBES = 3;

// Whether a TLS layer holds bytes nobody has asked it for: in OpenSSL, or in the pair of buffers
// Asio feeds it from.
template <class Stream> bool holds_input(const std::unique_ptr<Stream>& layer) {
  return layer && (SSL_has_pending(layer->native_handle()) == 1 ||
                   BIO_ctrl_pending(SSL_get_rbio(layer->native_handle())) != 0);
}

// hyper's `is_open` of an idle connection: its background read has seen nothing. An idle
// HTTP/1.1 connection that turns readable has been closed, reset or written to out of turn.
bool still_open(Connection& connection) {
  if (!connection.socket.is_open() || connection.buffer.size() != 0 ||
      holds_input(connection.tls) || holds_input(connection.tunnel_tls)) {
    return false;
  }
  pollfd waiting{.fd = connection.socket.native_handle(), .events = POLLIN, .revents = 0};
  return poll(&waiting, 1, 0) == 0;
}

} // namespace

void set_socket_options(boost::asio::ip::tcp::socket& socket) {
  boost::system::error_code ignored;
  std::ignore = socket.set_option(boost::asio::ip::tcp::no_delay(true), ignored);
  std::ignore = socket.set_option(boost::asio::socket_base::keep_alive(true), ignored);
  const int fd = socket.native_handle();
  const int secs = KEEPALIVE_SECS;
  const int probes = KEEPALIVE_PROBES;
#ifdef __APPLE__
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPALIVE, &secs, sizeof secs);
#else
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &secs, sizeof secs);
#endif
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &secs, sizeof secs);
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &probes, sizeof probes);
}

void Pool::sweep(std::chrono::steady_clock::time_point now, bool closed,
                 std::vector<std::unique_ptr<Connection>>& dropped) {
  for (auto entry = idle_.begin(); entry != idle_.end();) {
    auto& list = entry->second;
    std::erase_if(list, [&](std::unique_ptr<Connection>& connection) {
      if (now - connection->idle_since > idle_timeout_ || (closed && !still_open(*connection))) {
        dropped.push_back(std::move(connection));
        return true;
      }
      return false;
    });
    entry = list.empty() ? idle_.erase(entry) : std::next(entry);
  }
}

// Joining throws only when the thread cannot be joined, which `joinable` rules out.
// NOLINTNEXTLINE(bugprone-exception-escape)
Pool::~Pool() {
  {
    const std::scoped_lock lock{mutex_};
    stopping_ = true;
  }
  tick_.notify_all();
  if (sweeper_.joinable()) {
    sweeper_.join();
  }
}

void Pool::sweep_until_stopped() {
  constexpr std::chrono::nanoseconds MIN_CHECK = std::chrono::milliseconds(90);
  const auto every = std::max(idle_timeout_, MIN_CHECK);
  std::unique_lock lock{mutex_};
  while (!tick_.wait_for(lock, every, [this] { return stopping_; })) {
    std::vector<std::unique_ptr<Connection>> dropped;
    sweep(std::chrono::steady_clock::now(), true, dropped);
    // Closed outside the lock.
    lock.unlock();
    dropped.clear();
    lock.lock();
  }
}

std::unique_ptr<Connection> Pool::checkout(const std::string& key) {
  // Closed outside the lock.
  std::vector<std::unique_ptr<Connection>> dropped;
  const std::scoped_lock lock{mutex_};
  sweep(std::chrono::steady_clock::now(), false, dropped);
  const auto entry = idle_.find(key);
  if (entry == idle_.end()) {
    return nullptr;
  }
  auto& list = entry->second;
  std::unique_ptr<Connection> found;
  while (!list.empty() && !found) {
    std::unique_ptr<Connection> last = std::move(list.back());
    list.pop_back();
    if (still_open(*last)) {
      found = std::move(last);
    } else {
      dropped.push_back(std::move(last));
    }
  }
  if (list.empty()) {
    idle_.erase(entry);
  }
  return found;
}

void Pool::put(std::unique_ptr<Connection> connection) {
  std::vector<std::unique_ptr<Connection>> dropped;
  const auto now = std::chrono::steady_clock::now();
  connection->idle_since = now;
  const std::scoped_lock lock{mutex_};
  sweep(now, false, dropped);
  std::string key = connection->key;
  idle_[std::move(key)].push_back(std::move(connection));
  if (!sweeper_.joinable() && idle_timeout_ > std::chrono::nanoseconds::zero()) {
    sweeper_ = std::thread([this] { sweep_until_stopped(); });
  }
}

} // namespace eros::llm::http::detail
