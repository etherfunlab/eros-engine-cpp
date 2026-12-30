// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `AbortOnDrop` (`pipeline/stream.rs`): a call started ahead of the point that needs its
// result, and given up when its owner ends before it gets there.

#include "pipeline/notify.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/co_spawn.hpp>

#include <exception>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace eros::server {

// What `AbortOnDrop::join` says of a task that threw, for the log.
inline std::string message_of(const std::exception_ptr& thrown) {
  try {
    std::rethrow_exception(thrown);
  } catch (const std::exception& error) {
    return error.what();
  } catch (...) {
    return "unknown exception";
  }
}

// Runs a task beside its owner, on the owner's own strand, and cancels it when dropped: by an early
// return, an exception, or a cancellation of the owner, also one that comes inside `join`. A task
// that has finished is not touched. A turn that may not have one holds a `std::optional` of it.
template <class T> class AbortOnDrop {
public:
  // Starts `task`. `strand` is the owner's executor, `co_await asio::this_coro::executor`, and all
  // of this object is used on it.
  AbortOnDrop(const boost::asio::any_io_executor& strand, boost::asio::awaitable<T> task)
      : state_(std::make_shared<State>(strand)) {
    // The handler keeps the state, and so the signal, until the coroutine is done with its slot.
    boost::asio::co_spawn(
        strand, run(state_, std::move(task)),
        boost::asio::bind_cancellation_slot(
            state_->cancel.slot(), [state = state_](const std::exception_ptr& /*none*/) {}));
  }
  AbortOnDrop(AbortOnDrop&&) noexcept = default;
  AbortOnDrop(const AbortOnDrop&) = delete;
  AbortOnDrop& operator=(const AbortOnDrop&) = delete;
  AbortOnDrop& operator=(AbortOnDrop&&) = delete;
  // Only allocation fails here, which ends the process as it does in Rust.
  // NOLINTNEXTLINE(bugprone-exception-escape)
  ~AbortOnDrop() {
    if (state_ && !state_->result) {
      state_->cancel.emit(boost::asio::cancellation_type::terminal);
    }
  }

  // What the task returned, or what it threw, as a `JoinError` holds a panic. Awaited once. A
  // cancelled caller throws `operation_aborted`.
  boost::asio::awaitable<std::expected<T, std::exception_ptr>> join() {
    const std::shared_ptr<State> state = state_;
    if (!state->result) {
      co_await state->finished.notified();
    }
    // The task has finished, so there is a result.
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
    co_return std::move(*state->result);
  }

private:
  struct State {
    explicit State(const boost::asio::any_io_executor& strand) : finished(strand) {}
    boost::asio::cancellation_signal cancel;
    pipeline::Notify finished;
    std::optional<std::expected<T, std::exception_ptr>> result;
  };

  static boost::asio::awaitable<void> run(std::shared_ptr<State> state,
                                          boost::asio::awaitable<T> task) {
    try {
      // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
      // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
      T value = co_await std::move(task);
      state->result.emplace(std::move(value));
    } catch (...) {
      state->result.emplace(std::unexpect, std::current_exception());
    }
    state->finished.notify_one();
  }

  std::shared_ptr<State> state_;
};

} // namespace eros::server
