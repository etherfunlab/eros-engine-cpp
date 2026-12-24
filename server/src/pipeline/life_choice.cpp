// SPDX-License-Identifier: MIT
#include "pipeline/life_choice.hpp"

#include "app_state.hpp"
#include "error.hpp"
#include "log.hpp"

#include "eros/core/events_fwd.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/events.hpp"
#include "eros/store/repo/life_choices.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <format>
#include <optional>

namespace eros::server::pipeline::life_choice {

namespace asio = boost::asio;

namespace {

namespace life_choices = store::repo::life_choices;

// Whether she is apart from the user, by a separation she agreed to or because she was taken away:
// at `at_message`'s `sent_at`, or at `now` without one.
asio::awaitable<std::expected<bool, store::Error>> separated(store::Pool pool,
                                                             core::Uuid instance_id,
                                                             std::optional<core::Uuid> at_message,
                                                             core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto current =
      co_await store::repo::events::current(pool, instance_id, at_message, now, std::nullopt);
  if (!current) {
    co_return std::unexpected(current.error());
  }
  co_return current->foreground && (current->foreground->kind == core::EventKind::TakingSpace ||
                                    current->foreground->kind == core::EventKind::TakenAway);
}

} // namespace

asio::awaitable<std::expected<bool, AppError>> convert_ignored_ask(AppState state,
                                                                   core::Uuid session_id,
                                                                   core::Uuid instance_id,
                                                                   core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto message =
      co_await store::repo::chat::message_by_id_in_session(state.pool, session_id, user_message_id);
  if (!message) {
    co_return std::unexpected(AppError::sqlx(message.error()));
  }
  if (!*message) {
    co_return false;
  }
  const core::Timestamp sent_at = (*message)->sent_at;
  const auto choice = co_await life_choices::pending(state.pool, session_id, sent_at);
  if (!choice) {
    co_return std::unexpected(AppError::sqlx(choice.error()));
  }
  if (!*choice || (*choice)->asked_at > sent_at) {
    co_return false;
  }
  const auto apart = co_await separated(state.pool, instance_id, user_message_id, sent_at);
  if (!apart) {
    co_return std::unexpected(AppError::sqlx(apart.error()));
  }
  if (*apart) {
    co_return false;
  }
  const auto resolved =
      co_await life_choices::resolve(state.pool, (*choice)->id, "ignored", sent_at);
  if (!resolved) {
    co_return std::unexpected(AppError::sqlx(resolved.error()));
  }
  if (!*resolved) {
    co_return false;
  }
  log::info(log::kTarget, std::format("her ask was answered in words session_id={} choice_id={}",
                                      session_id.to_string(), (*choice)->id.to_string()));
  co_return true;
}

} // namespace eros::server::pipeline::life_choice
