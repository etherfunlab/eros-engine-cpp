// SPDX-License-Identifier: MIT
#include "pipeline/chat_queue.hpp"

#include "app_state.hpp"
#include "log.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/stream.hpp"
#include "rng.hpp"

#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/chat_queue.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/system/system_error.hpp>

#include <expected>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace eros::server::pipeline::chat_queue {

namespace asio = boost::asio;

namespace {

// The `system_error` row a session gets for a turn that failed.
constexpr const char* FAILURE_NOTICE = "AI 回复失败，请稍后再试";

// Whether the message has a stored reply, or was met with silence.
asio::awaitable<std::expected<bool, store::Error>> turn_already_served(store::Pool pool,
                                                                       core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await store::query_scalar<bool>(
      "SELECT EXISTS (SELECT 1 FROM engine.chat_messages "
      "WHERE user_message_id = $1 AND role = 'assistant') "
      "OR COALESCE((SELECT ghost_decision FROM engine.chat_messages WHERE id = $1), false)")
      .bind(user_message_id)
      .fetch_one(**connection);
}

} // namespace

asio::awaitable<TurnOutcome> drive_to_exhaustion(AppState state, TurnInputs in, FrameSink tap,
                                                 Rng* rng) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto cancellation = co_await asio::this_coro::cancellation_state;
  bool done = false;
  std::optional<std::string> last_error;
  // A store call cut short by a cancellation comes back as an ordinary error, which most of the
  // turn only logs. The turn must not go on from there, so its next frame ends it.
  FrameSink tally = [&cancellation, &done, &last_error, &tap](ProtocolFrame frame) {
    if (cancellation.cancelled() != asio::cancellation_type::none) {
      throw boost::system::system_error(asio::error::operation_aborted);
    }
    if (std::holds_alternative<ProtocolFrame::Done>(frame.value)) {
      done = true;
    } else if (const auto* error = std::get_if<ProtocolFrame::Error>(&frame.value)) {
      last_error = error->message;
    }
    tap(std::move(frame));
  };
  co_await run_stream_with(std::move(state), std::move(in), std::move(tally), rng);
  co_return done ? TurnOutcome{} : TurnOutcome{.failure = std::move(last_error)};
}

asio::awaitable<void> settle_turn(AppState state, ClaimedTurn turn, TurnOutcome outcome) {
  namespace queue = store::repo::chat_queue;
  bool served = !outcome.failure;
  if (!served) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto answered = co_await turn_already_served(state.pool, turn.user_message_id);
    served = answered.value_or(false);
  }
  std::expected<void, store::Error> settled;
  if (served) {
    settled = co_await queue::mark_done(state.pool, turn.queue_id);
  } else {
    settled = co_await queue::mark_failed_with_notice(state.pool, turn.queue_id,
                                                      std::move(*outcome.failure), FAILURE_NOTICE);
  }
  if (!settled) {
    log::warn(log::kTarget,
              std::format("chat-queue: ladder update failed: {} queue_id={}",
                          store::to_string(settled.error()), turn.queue_id.to_string()));
  }
}

} // namespace eros::server::pipeline::chat_queue
