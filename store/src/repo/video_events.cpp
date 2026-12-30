// SPDX-License-Identifier: MIT
#include "eros/store/repo/video_events.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/session_archive.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

namespace eros::store::repo::video_events {

namespace asio = boost::asio;

std::expected<VideoEvent, Error> from_row(const Row& row, std::type_identity<VideoEvent> /*type*/) {
  RowReader r{row};
  return r.finish(VideoEvent{
      .id = r.get<core::Uuid>("id"),
      .message_id = r.get<core::Uuid>("message_id"),
      .status = r.get<std::string>("status"),
      .prompt = r.get<std::optional<std::string>>("prompt"),
      .last_failure = r.get<std::optional<std::string>>("last_failure"),
      .created_at = r.get<core::Timestamp>("created_at"),
      .finished_at = r.get<std::optional<core::Timestamp>>("finished_at"),
  });
}

asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
insert_pending_if_live(Pool pool, core::Uuid session_id, core::Uuid message_id,
                       core::Value inputs) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An early return past `begin` returns the connection inside the transaction: the pool closes
  // it and the server rolls the transaction back, as dropping sqlx's `Transaction` does.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto live = co_await session_archive::lock_live_session(**connection, session_id);
  if (!live) {
    co_return std::unexpected(std::move(live.error()));
  }
  if (!*live) {
    co_return std::optional<core::Uuid>{};
  }
  auto id = co_await query_scalar<core::Uuid>(
                "INSERT INTO engine.chat_video_events (message_id, status, inputs) SELECT m.id, "
                "'pending', $3 FROM engine.chat_messages m WHERE m.id = $2 AND m.session_id = $1 "
                "RETURNING id")
                .bind(session_id)
                .bind(message_id)
                .bind(inputs)
                .fetch_optional(**connection);
  if (!id) {
    co_return std::unexpected(std::move(id.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return *id;
}

asio::awaitable<std::expected<bool, Error>> finish_if_live(Pool pool, core::Uuid session_id,
                                                           core::Uuid id, VideoEventFinish f) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An early return past `begin` returns the connection inside the transaction: the pool closes
  // it and the server rolls the transaction back, as dropping sqlx's `Transaction` does.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto live = co_await session_archive::lock_live_session(**connection, session_id);
  if (!live) {
    co_return std::unexpected(std::move(live.error()));
  }
  if (!*live) {
    co_return false;
  }
  auto written =
      co_await query(
          "UPDATE engine.chat_video_events SET status = $2, prompt = $3, generation_id = $4, "
          "attempts = $5, last_failure = $6, llm_attempts = $7, gateway_errors = $8, finished_at = "
          "clock_timestamp() WHERE id = $1 AND status = 'pending' AND message_id IN (SELECT m.id "
          "FROM engine.chat_messages m WHERE m.session_id = $9)")
          .bind(id)
          .bind(f.status)
          .bind(f.prompt)
          .bind(f.generation_id)
          .bind(f.attempts)
          .bind(f.last_failure)
          .bind(f.llm_attempts)
          .bind(f.gateway_errors)
          .bind(session_id)
          .execute(**connection);
  if (!written) {
    co_return std::unexpected(std::move(written.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return *written > 0;
}

asio::awaitable<std::expected<std::optional<VideoEvent>, Error>> get(Pool pool, core::Uuid id,
                                                                     core::Uuid message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<VideoEvent>(
      "SELECT id, message_id, status, prompt, last_failure, created_at, finished_at FROM "
      "engine.chat_video_events WHERE id = $1 AND message_id = $2")
      .bind(id)
      .bind(message_id)
      .fetch_optional(**connection);
}

} // namespace eros::store::repo::video_events
