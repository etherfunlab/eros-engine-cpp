// SPDX-License-Identifier: MIT
#include "pipeline/activity.hpp"

#include "app_state.hpp"
#include "byoc.hpp"
#include "error.hpp"

#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/activity.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/life_choices.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace eros::server::pipeline::activity {

namespace {

namespace asio = boost::asio;
namespace repo = store::repo::activity;

AppError conflict(std::string_view code, std::string message, std::string user_message) {
  return AppError::stream_pre({
      .status = 409,
      .code = code,
      .message = std::move(message),
      .user_message = std::move(user_message),
      .original_user_message_id = std::nullopt,
  });
}

AppError in_progress() {
  return conflict("activity_in_progress", "a date of this persona is in progress",
                  "你们正在约会中");
}

AppError ended() { return conflict("activity_ended", "this date has ended", "这次约会已经结束"); }

AppError choice_pending() {
  return conflict("choice_pending", "a life choice of this persona awaits an answer",
                  "对方还在等你回答之前的事");
}

} // namespace

asio::awaitable<std::expected<TurnSession, store::Error>> turn_session(store::Pool pool,
                                                                       core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto activity = co_await repo::by_sub_session(pool, session_id);
  if (!activity) {
    co_return std::unexpected(std::move(activity.error()));
  }
  const core::Uuid relationship = *activity ? (*activity)->session_id : session_id;
  co_return TurnSession{.relationship = relationship, .activity = std::move(*activity)};
}

asio::awaitable<std::expected<void, AppError>>
admit_send(AppState state, store::repo::chat::ChatSession session, core::Uuid instance_id,
           std::string client_msg_id, std::optional<core::UserAction> action, bool byoc,
           core::Timestamp now) {
  using Out = std::expected<void, AppError>;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto held = co_await store::repo::chat::has_user_message(state.pool, session.id,
                                                                 std::move(client_msg_id));
  if (!held) {
    co_return std::unexpected(AppError::sqlx(held.error()));
  }
  if (*held) {
    co_return Out{};
  }
  const bool invites = action && std::holds_alternative<core::UserAction::Date>(action->value);

  if (session.channel == "activity") {
    const auto date = co_await repo::by_sub_session(state.pool, session.id);
    if (!date) {
      co_return std::unexpected(AppError::sqlx(date.error()));
    }
    if (!*date || (*date)->status_at(now) != repo::ActivityStatus::Ongoing) {
      co_return std::unexpected(ended());
    }
    if (invites) {
      co_return std::unexpected(in_progress());
    }
    co_return Out{};
  }

  if (invites) {
    if (byoc) {
      co_return std::unexpected(byoc::unsupported("date invitations"));
    }
    const auto pending =
        co_await store::repo::life_choices::pending_for_instance(state.pool, instance_id, now);
    if (!pending) {
      co_return std::unexpected(AppError::sqlx(pending.error()));
    }
    if (*pending) {
      co_return std::unexpected(choice_pending());
    }
  }

  const auto unsettled = co_await repo::unsettled_for_instance(state.pool, instance_id);
  if (!unsettled) {
    co_return std::unexpected(AppError::sqlx(unsettled.error()));
  }
  if (*unsettled && (*unsettled)->status_at(now) == repo::ActivityStatus::Ongoing) {
    co_return std::unexpected(in_progress());
  }
  // A date whose clock ran out is settled here by the stage that opens dates.
  co_return Out{};
}

} // namespace eros::server::pipeline::activity
