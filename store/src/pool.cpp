// SPDX-License-Identifier: MIT
// sqlx-core 0.8.6's `Pool`: `pool/inner.rs` for acquire, release and the idle reaper, and
// `pool/connection.rs` for what a returned connection goes through. sqlx's fair semaphore is a
// count of free permits and a queue of waiters, under one mutex with the idle connections. A
// permit is held by every connection in use or being opened, and by an acquire while it looks at
// the idle set; idle connections hold none.

#include "eros/store/pool.hpp"

#include "connection_internal.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/options.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/error_code.hpp>

#include <libpq-fe.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace eros::store {

namespace asio = boost::asio;
using Clock = std::chrono::steady_clock;

namespace detail {

// A connection in use or on its way back: sqlx's `Live`.
struct Live {
  Connection connection;
  Clock::time_point created_at;
};

// sqlx's `Idle`.
struct Idle {
  Live live;
  Clock::time_point idle_since;
};

// An acquire waiting for a permit. `signal` wakes it on its own executor; `granted` is set, under
// the pool's mutex, when a permit is handed to it.
struct Waiter {
  explicit Waiter(const asio::any_io_executor& executor) : signal(executor, 1) {}

  asio::experimental::concurrent_channel<void(boost::system::error_code)> signal;
  bool granted = false;
};

struct PoolState {
  PoolState(asio::any_io_executor executor, ConnectOptions connect_options, PoolOptions options)
      : executor(std::move(executor)), connect_options(std::move(connect_options)),
        options(options), permits(options.max_connections) {}
  PoolState(const PoolState&) = delete;
  PoolState& operator=(const PoolState&) = delete;
  PoolState(PoolState&&) = delete;
  PoolState& operator=(PoolState&&) = delete;
  // Stops the reaper, which holds no reference to the pool while it sleeps.
  // Only allocation fails here, which ends the process as it does in Rust.
  // NOLINTNEXTLINE(bugprone-exception-escape)
  ~PoolState() {
    if (reaper_timer) {
      asio::post(reaper_timer->get_executor(), [timer = reaper_timer] { timer->cancel(); });
    }
  }

  // The fair semaphore's `try_acquire(1)`: a free permit, unless another acquire waits for one.
  bool try_take_permit() {
    const std::scoped_lock lock(mutex);
    if (!waiters.empty() || permits == 0) {
      return false;
    }
    --permits;
    return true;
  }

  // A permit given back: to the first waiter, else to the free ones.
  void give_permit() {
    std::shared_ptr<Waiter> next;
    {
      const std::scoped_lock lock(mutex);
      if (waiters.empty()) {
        ++permits;
        return;
      }
      next = std::move(waiters.front());
      waiters.pop_front();
      next->granted = true;
    }
    std::ignore = next->signal.try_send(boost::system::error_code{});
  }

  // `pop_idle`, the oldest first, with a permit held.
  std::optional<Idle> pop_idle() {
    const std::scoped_lock lock(mutex);
    if (idle.empty()) {
      return std::nullopt;
    }
    Idle oldest = std::move(idle.front());
    idle.pop_front();
    return oldest;
  }

  // `try_increment_size`, with a permit held.
  bool try_increment_size() {
    const std::scoped_lock lock(mutex);
    if (size >= options.max_connections) {
      return false;
    }
    ++size;
    return true;
  }

  // `release`: the connection idle from now, then its permit given back.
  void release(Live live) {
    {
      const std::scoped_lock lock(mutex);
      idle.push_back(Idle{.live = std::move(live), .idle_since = Clock::now()});
    }
    give_permit();
  }

  // `DecrementSizeGuard` dropped: one connection fewer, then its permit given back.
  void forget() {
    {
      const std::scoped_lock lock(mutex);
      --size;
    }
    give_permit();
  }

  std::size_t current_size() const {
    const std::scoped_lock lock(mutex);
    return size;
  }

  std::size_t current_idle() const {
    const std::scoped_lock lock(mutex);
    return idle.size();
  }

  const asio::any_io_executor executor;
  const ConnectOptions connect_options;
  const PoolOptions options;
  // The reaper's timer, on a strand of `executor`; none when there is no reaper.
  std::shared_ptr<asio::steady_timer> reaper_timer;

  mutable std::mutex mutex;
  std::deque<Idle> idle;
  std::deque<std::shared_ptr<Waiter>> waiters;
  std::uint32_t permits;
  // Every connection open or being opened: idle, in use, or on its way back.
  std::uint32_t size = 0;
};

struct PoolAccess {
  static PoolConnection connection(std::shared_ptr<PoolState> pool, Live live) {
    return PoolConnection{std::move(pool), std::move(live.connection), live.created_at};
  }
  static Pool pool(std::shared_ptr<PoolState> state) { return Pool{std::move(state)}; }
  // sqlx's `release` of the connection `connect_with` acquired: idle at once, without a ping.
  static void put_idle(PoolConnection connection) {
    auto pool = std::move(connection.pool_);
    pool->release(Live{
        .connection = std::move(connection.connection_),
        .created_at = connection.created_at_,
    });
  }
};

} // namespace detail

namespace {

using detail::Idle;
using detail::Live;
using detail::PoolAccess;
using detail::PoolState;
using detail::Waiter;

// A permit (`sized` false), or sqlx's `DecrementSizeGuard` (`sized` true): a permit and a place in
// `size()`. Given back when dropped, unless taken.
class Hold {
public:
  Hold(std::shared_ptr<PoolState> state, bool sized) : state_(std::move(state)), sized_(sized) {}
  Hold(Hold&& other) noexcept : state_(std::move(other.state_)), sized_(other.sized_) {}
  Hold(const Hold&) = delete;
  Hold& operator=(const Hold&) = delete;
  Hold& operator=(Hold&&) = delete;
  // Only allocation or a broken mutex fails here, which ends the process as it does in Rust.
  // NOLINTNEXTLINE(bugprone-exception-escape)
  ~Hold() {
    if (!state_) {
      return;
    }
    if (sized_) {
      state_->forget();
    } else {
      state_->give_permit();
    }
  }

  // The permit now stands for a connection counted in `size()`.
  void count() { sized_ = true; }
  [[nodiscard]] const std::shared_ptr<PoolState>& state() const { return state_; }
  // Its owner keeps the permit and the place from here on.
  std::shared_ptr<PoolState> take() { return std::move(state_); }

private:
  std::shared_ptr<PoolState> state_;
  bool sized_;
};

Error timed_out() { return Error{.kind = ErrorKind::PoolTimedOut, .message = {}}; }

bool is_cancelled(const Error& error) {
  return error.kind == ErrorKind::Io && error.message == detail::cancelled_error().message;
}

// Whether the coroutine whose `this_coro::cancellation_state` this is has been cancelled. Once it
// has, Asio throws at its next `co_await` of an operation or of another awaitable, so each such
// await that may follow a cancellation is guarded by this check. Reading the state is itself no
// such await.
bool cancelled(const asio::cancellation_state& cancellation) {
  return cancellation.cancelled() != asio::cancellation_type::none;
}

bool beyond_max_lifetime(const PoolOptions& options, const Live& live) {
  return options.max_lifetime && Clock::now() - live.created_at > *options.max_lifetime;
}

bool beyond_idle_timeout(const PoolOptions& options, const Idle& idle) {
  return options.idle_timeout && Clock::now() - idle.idle_since > *options.idle_timeout;
}

// A held connection back in the idle set.
void put_idle(Hold hold, Live live) { hold.take()->release(std::move(live)); }

// sqlx's `rt::timeout(timeout, task)`, on the strand the caller runs on, where `cancel_after` is
// safe. A task cancelled by it fails with `PoolTimedOut`.
template <class T>
asio::awaitable<std::expected<T, Error>> within(Clock::duration timeout,
                                                asio::awaitable<std::expected<T, Error>> task) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto strand = co_await asio::this_coro::executor;
  const auto cancellation = co_await asio::this_coro::cancellation_state;
  auto [thrown, done] = co_await asio::co_spawn(
      strand, std::move(task), asio::cancel_after(timeout, asio::as_tuple(asio::use_awaitable)));
  if (thrown) {
    std::rethrow_exception(thrown);
  }
  // Cancelled by the timeout rather than by the caller.
  if (!done && is_cancelled(done.error()) && !cancelled(cancellation)) {
    co_return std::unexpected(timed_out());
  }
  co_return std::move(done);
}

// sqlx's `acquire_permit`: a free permit at once if nobody waits, else one in turn.
asio::awaitable<std::optional<Error>> take_permit(std::shared_ptr<PoolState> state) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  auto waiter = std::make_shared<Waiter>(executor);
  bool free = false;
  {
    const std::scoped_lock lock(state->mutex);
    if (state->waiters.empty() && state->permits > 0) {
      --state->permits;
      free = true;
    } else {
      state->waiters.push_back(waiter);
    }
  }
  if (free) {
    co_return std::nullopt;
  }
  auto [error] = co_await waiter->signal.async_receive(asio::as_tuple(asio::use_awaitable));
  if (!error) {
    co_return std::nullopt;
  }
  bool granted = false;
  {
    const std::scoped_lock lock(state->mutex);
    granted = waiter->granted;
    if (!granted) {
      std::erase(state->waiters, waiter);
    }
  }
  // A permit handed over as the wait was cancelled goes on to the next waiter.
  if (granted) {
    state->give_permit();
  }
  co_return detail::cancelled_error();
}

// sqlx retries a connect refused by a server still starting, or one that has too many
// connections for now.
bool retryable(const Error& error) {
  if (error.kind == ErrorKind::Io) {
    return error.message == detail::os_error_text(ECONNREFUSED);
  }
  return error.kind == ErrorKind::Database && error.database &&
         (error.database->code == "53300" || error.database->code == "57P03");
}

// sqlx's `PoolInner::connect`: a new connection, retried with a doubling backoff while the error
// is a transient one, until `deadline`.
asio::awaitable<std::expected<Live, Error>> open(std::shared_ptr<PoolState> state,
                                                 Clock::time_point deadline) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const auto cancellation = co_await asio::this_coro::cancellation_state;
  if (Clock::now() >= deadline) {
    co_return std::unexpected(timed_out());
  }
  Clock::duration backoff = std::chrono::milliseconds(10);
  const Clock::duration max_backoff = (deadline - Clock::now()) / 5;
  asio::steady_timer timer(executor);
  while (true) {
    if (Clock::now() >= deadline) {
      co_return std::unexpected(timed_out());
    }
    if (cancelled(cancellation)) {
      co_return std::unexpected(detail::cancelled_error());
    }
    auto connected = co_await Connection::connect(state->connect_options);
    if (connected) {
      co_return Live{.connection = std::move(*connected), .created_at = Clock::now()};
    }
    if (!retryable(connected.error())) {
      co_return std::unexpected(std::move(connected.error()));
    }
    if (cancelled(cancellation)) {
      co_return std::unexpected(detail::cancelled_error());
    }
    timer.expires_after(backoff);
    auto [error] = co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
    if (error) {
      co_return std::unexpected(detail::cancelled_error());
    }
    backoff = std::min(backoff * 2, max_backoff);
  }
}

// sqlx's `check_idle_conn`, with upstream's `before_acquire` as `ping_after_idle`: the
// connection, or none when its ping failed and it was closed.
asio::awaitable<std::optional<Live>> check_idle(std::shared_ptr<PoolState> state, Idle idle) {
  // clang-tidy's analyzer reads the first await of an awaitable as a call through an uninitialised
  // pointer. Awaiting the executor first, which completes at once, keeps it from that path; the
  // analyzer does not model the frame of that await either.
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await asio::this_coro::executor;
  const PoolOptions& options = state->options;
  if (options.test_before_acquire || Clock::now() - idle.idle_since >= options.ping_after_idle) {
    auto pinged = co_await ping(idle.live.connection);
    if (!pinged) {
      idle.live.connection.close();
      co_return std::nullopt;
    }
  }
  co_return std::move(idle.live);
}

// The body of sqlx's `PoolInner::acquire`, on a strand of the pool's executor.
asio::awaitable<std::expected<PoolConnection, Error>> acquire_on(std::shared_ptr<PoolState> state,
                                                                 Clock::time_point deadline) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const auto cancellation = co_await asio::this_coro::cancellation_state;
  while (true) {
    if (cancelled(cancellation)) {
      co_return std::unexpected(detail::cancelled_error());
    }
    if (auto failed = co_await take_permit(state)) {
      co_return std::unexpected(std::move(*failed));
    }
    Hold hold{state, false};
    if (cancelled(cancellation)) {
      co_return std::unexpected(detail::cancelled_error());
    }
    if (auto idle = state->pop_idle()) {
      hold.count();
      auto live = co_await check_idle(state, std::move(*idle));
      if (live) {
        co_return PoolAccess::connection(hold.take(), std::move(*live));
      }
      if (cancelled(cancellation)) {
        co_return std::unexpected(detail::cancelled_error());
      }
    } else if (state->try_increment_size()) {
      hold.count();
    } else {
      // Woken with no connection to take and no room to open one: sqlx yields and tries again.
      {
        const Hold given_back = std::move(hold);
      }
      co_await asio::post(executor, asio::use_awaitable);
      continue;
    }
    auto live = co_await open(state, deadline);
    if (!live) {
      co_return std::unexpected(std::move(live.error()));
    }
    co_return PoolAccess::connection(hold.take(), std::move(*live));
  }
}

// `PoolInner::acquire`: the body within `acquire_timeout`.
asio::awaitable<std::expected<PoolConnection, Error>>
acquire_within(std::shared_ptr<PoolState> state) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto cancellation = co_await asio::this_coro::cancellation_state;
  if (cancelled(cancellation)) {
    co_return std::unexpected(detail::cancelled_error());
  }
  const Clock::duration timeout = state->options.acquire_timeout;
  const auto deadline = Clock::now() + timeout;
  co_return co_await within(timeout, acquire_on(state, deadline));
}

// sqlx's `try_min_connections`: connections opened and put idle until there are
// `min_connections`, without waiting for a permit.
asio::awaitable<std::expected<void, Error>> top_up(std::shared_ptr<PoolState> state,
                                                   Clock::time_point deadline) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto cancellation = co_await asio::this_coro::cancellation_state;
  while (state->current_size() < state->options.min_connections) {
    if (cancelled(cancellation)) {
      co_return std::unexpected(detail::cancelled_error());
    }
    if (!state->try_take_permit()) {
      co_return std::expected<void, Error>{};
    }
    Hold hold{state, false};
    if (!state->try_increment_size()) {
      co_return std::expected<void, Error>{};
    }
    hold.count();
    auto live = co_await open(state, deadline);
    if (!live) {
      co_return std::unexpected(std::move(live.error()));
    }
    put_idle(std::move(hold), std::move(*live));
  }
  co_return std::expected<void, Error>{};
}

// sqlx's `min_connections_maintenance`: `top_up` until `deadline`, its failure dropped.
asio::awaitable<void> maintain(std::shared_ptr<PoolState> state, Clock::time_point deadline) {
  std::ignore = co_await within(deadline - Clock::now(), top_up(state, deadline));
}

// `maintain` on a coroutine of its own, with sqlx's default deadline of 300 s.
void spawn_maintenance(const std::shared_ptr<PoolState>& state) {
  if (state->options.min_connections == 0) {
    return;
  }
  constexpr std::chrono::seconds DEADLINE{300};
  asio::co_spawn(asio::make_strand(state->executor), maintain(state, Clock::now() + DEADLINE),
                 asio::detached);
}

// Whether the connection waits for its next statement inside a transaction, one that failed
// included. A connection cancelled mid-query is dirty, and one with a result unread is active.
bool idle_in_transaction(Connection* connection) {
  const detail::ConnectionState* state = detail::ConnectionAccess::state(*connection);
  if (state == nullptr || state->dirty || PQstatus(state->conn) != CONNECTION_OK) {
    return false;
  }
  const PGTransactionStatusType status = PQtransactionStatus(state->conn);
  return status == PQTRANS_INTRANS || status == PQTRANS_INERROR;
}

// sqlx's `Floating::return_to_pool`: a connection past `max_lifetime`, or whose ping fails, is
// closed; any other goes back idle. sqlx's dropped `Transaction` has queued a `ROLLBACK` by then,
// which its ping sends ahead of the `Sync`; the ping fails with it.
asio::awaitable<void> return_to_pool(Hold hold, Live live) {
  const auto state = hold.state();
  bool returned = false;
  if (!beyond_max_lifetime(state->options, live)) {
    std::expected<void, Error> usable;
    if (idle_in_transaction(&live.connection)) {
      usable = co_await rollback(live.connection);
    }
    if (usable) {
      usable = co_await ping(live.connection);
    }
    returned = usable.has_value();
  }
  if (returned) {
    put_idle(std::move(hold), std::move(live));
    co_return;
  }
  live.connection.close();
  {
    const Hold closed = std::move(hold);
  }
  spawn_maintenance(state);
}

// sqlx's maintenance task: every period, each idle connection past `idle_timeout` or
// `max_lifetime` is closed, with `min_connections` kept, and each other one is put back idle.
// It holds the pool only while it sweeps.
asio::awaitable<void> reap(std::weak_ptr<PoolState> pool, std::shared_ptr<asio::steady_timer> timer,
                           Clock::duration period) {
  while (auto state = pool.lock()) {
    const auto next_run = Clock::now() + period;
    for (std::size_t count = state->current_idle(); count > 0; --count) {
      if (!state->try_take_permit()) {
        continue;
      }
      Hold hold{state, false};
      auto idle = state->pop_idle();
      if (!idle) {
        continue;
      }
      hold.count();
      if (beyond_idle_timeout(state->options, *idle) ||
          beyond_max_lifetime(state->options, idle->live)) {
        idle->live.connection.close();
        {
          const Hold closed = std::move(hold);
        }
        if (state->options.min_connections > 0) {
          co_await maintain(state, next_run);
        }
      } else {
        put_idle(std::move(hold), std::move(idle->live));
      }
    }
    state.reset();
    timer->expires_at(next_run);
    auto [error] = co_await timer->async_wait(asio::as_tuple(asio::use_awaitable));
    if (error) {
      co_return;
    }
  }
}

// sqlx's `spawn_maintenance_tasks`: the reaper, every `min(max_lifetime, idle_timeout)`; without
// either, `min_connections` opened once.
void start_reaper(const std::shared_ptr<PoolState>& state) {
  const PoolOptions& options = state->options;
  std::optional<std::chrono::milliseconds> period = options.max_lifetime;
  if (options.idle_timeout) {
    period = period ? std::min(*period, *options.idle_timeout) : *options.idle_timeout;
  }
  if (!period) {
    spawn_maintenance(state);
    return;
  }
  const auto strand = asio::make_strand(state->executor);
  state->reaper_timer = std::make_shared<asio::steady_timer>(strand);
  asio::co_spawn(strand, reap(state, state->reaper_timer, *period), asio::detached);
}

} // namespace

PoolConnection::PoolConnection() = default;

PoolConnection::PoolConnection(std::shared_ptr<detail::PoolState> pool, Connection connection,
                               Clock::time_point created_at)
    : pool_(std::move(pool)), connection_(std::move(connection)), created_at_(created_at) {}

PoolConnection::PoolConnection(PoolConnection&& other) noexcept = default;

PoolConnection& PoolConnection::operator=(PoolConnection&& other) noexcept {
  if (this != &other) {
    give_back();
    pool_ = std::move(other.pool_);
    connection_ = std::move(other.connection_);
    created_at_ = other.created_at_;
  }
  return *this;
}

PoolConnection::~PoolConnection() { give_back(); }

// sqlx's `Drop for PoolConnection`, which spawns `return_to_pool`. A connection left by a
// cancelled operation or with a result unread is closed here instead: neither must reach the next
// user.
// Only allocation or a broken mutex fails here, which ends the process as it does in Rust.
// NOLINTNEXTLINE(bugprone-exception-escape)
void PoolConnection::give_back() noexcept {
  if (!pool_) {
    return;
  }
  Hold hold{std::move(pool_), true};
  if (!connection_.is_clean() && !idle_in_transaction(&connection_)) {
    connection_.close();
    const auto state = hold.state();
    {
      const Hold closed = std::move(hold);
    }
    spawn_maintenance(state);
    return;
  }
  const auto executor = hold.state()->executor;
  asio::co_spawn(executor,
                 return_to_pool(std::move(hold),
                                Live{
                                    .connection = std::move(connection_),
                                    .created_at = created_at_,
                                }),
                 asio::detached);
}

Pool::Pool() = default;

Pool::Pool(std::shared_ptr<detail::PoolState> state) : state_(std::move(state)) {}

asio::awaitable<std::expected<Pool, Error>>
Pool::connect(asio::any_io_executor executor, ConnectOptions options, PoolOptions pool_options) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto cancellation = co_await asio::this_coro::cancellation_state;
  auto state = std::make_shared<PoolState>(executor, std::move(options), pool_options);
  start_reaper(state);
  if (pool_options.min_connections > 0) {
    const Clock::duration timeout = pool_options.acquire_timeout;
    auto filled = co_await asio::co_spawn(asio::make_strand(executor),
                                          within(timeout, top_up(state, Clock::now() + timeout)),
                                          asio::use_awaitable);
    if (!filled) {
      co_return std::unexpected(std::move(filled.error()));
    }
    if (cancelled(cancellation)) {
      co_return std::unexpected(detail::cancelled_error());
    }
  }
  auto connection = co_await asio::co_spawn(asio::make_strand(executor), acquire_within(state),
                                            asio::use_awaitable);
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  PoolAccess::put_idle(std::move(*connection));
  co_return PoolAccess::pool(std::move(state));
}

asio::awaitable<std::expected<PoolConnection, Error>> Pool::acquire() const {
  return asio::co_spawn(asio::make_strand(state_->executor), acquire_within(state_),
                        asio::use_awaitable);
}

std::size_t Pool::size() const { return state_->current_size(); }

std::size_t Pool::num_idle() const { return state_->current_idle(); }

asio::awaitable<std::expected<Pool, Error>> build(asio::any_io_executor executor,
                                                  std::string database_url) {
  auto options = parse_url(database_url, process_environment());
  if (!options) {
    co_return std::unexpected(std::move(options.error()));
  }
  co_return co_await build(std::move(executor), std::move(*options));
}

asio::awaitable<std::expected<Pool, Error>> build(asio::any_io_executor executor,
                                                  ConnectOptions options) {
  // Upstream's `PING_AFTER_IDLE`.
  constexpr std::chrono::seconds PING_AFTER_IDLE{60};
  PoolOptions pool_options;
  pool_options.max_connections = 20;
  pool_options.acquire_timeout = std::chrono::seconds(5);
  pool_options.test_before_acquire = false;
  pool_options.ping_after_idle = PING_AFTER_IDLE;
  co_return co_await Pool::connect(std::move(executor), std::move(options), pool_options);
}

} // namespace eros::store
