// SPDX-License-Identifier: MIT
#include "eros/store/repo/image_events.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

namespace eros::store::repo::image_events {

namespace asio = boost::asio;

asio::awaitable<std::expected<std::optional<LastWorn>, Error>>
last_worn(Pool pool, core::Uuid instance_id, std::optional<core::Uuid> driving_message,
          std::optional<core::Timestamp> now, std::int32_t window_minutes) {
  using Columns =
      std::tuple<std::string, std::optional<std::string>, std::optional<std::string>, std::int32_t>;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row =
      co_await query_as<Columns>(
          "WITH m AS ( SELECT COALESCE((SELECT sent_at FROM engine.chat_messages WHERE id = $2), "
          "$3) AS t ) SELECT COALESCE(e.inputs->>'clothing', ''), e.inputs->>'clothing_source', "
          "e.inputs->>'wear', floor(extract(epoch FROM (m.t - e.created_at)) / 60)::int FROM "
          "engine.chat_images_events e, m WHERE e.instance_id = $1 AND e.created_at < m.t AND "
          "e.created_at >= m.t - make_interval(mins => $4) AND (COALESCE(e.inputs->>'clothing', "
          "'') <> '' OR e.inputs->>'wear' IS NOT NULL) ORDER BY e.created_at DESC LIMIT 1")
          .bind(instance_id)
          .bind(driving_message)
          .bind(now)
          .bind(window_minutes)
          .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return std::optional<LastWorn>{};
  }
  auto& [clothing, source, wear, minutes] = **row;
  co_return LastWorn{
      .clothing = std::move(clothing),
      .source = std::move(source),
      .wear = std::move(wear),
      .minutes = minutes,
  };
}

asio::awaitable<std::expected<std::optional<std::string>, Error>>
composed_prompt_in_session(Pool pool, core::Uuid event_id, core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto prompt =
      co_await query_scalar<std::optional<std::string>>(
          "SELECT composed_prompt FROM engine.chat_images_events WHERE id = $1 AND session_id = $2")
          .bind(event_id)
          .bind(session_id)
          .fetch_optional(**connection);
  if (!prompt) {
    co_return std::unexpected(std::move(prompt.error()));
  }
  if (!*prompt) {
    co_return std::optional<std::string>{};
  }
  co_return std::move(**prompt);
}

asio::awaitable<std::expected<std::optional<core::Value>, Error>>
inputs_in_session(Pool pool, core::Uuid event_id, core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<core::Value>(
      "SELECT inputs FROM engine.chat_images_events WHERE id = $1 AND session_id = $2")
      .bind(event_id)
      .bind(session_id)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<core::Uuid, Error>> record(Pool pool, ImageComposeEventInsert ev) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<core::Uuid>(
      "INSERT INTO engine.chat_images_events (source, user_id, instance_id, session_id, status, "
      "inputs, subject, caption, composed_prompt, variant, generation_id, attempts, last_failure, "
      "llm_attempts, gateway_errors) VALUES ($1,$2,$3,$4,$5,$6,$7,$8,$9,$10,$11,$12,$13,$14,$15) "
      "RETURNING id")
      .bind(ev.source)
      .bind(ev.user_id)
      .bind(ev.instance_id)
      .bind(ev.session_id)
      .bind(ev.status)
      .bind(ev.inputs)
      .bind(ev.subject)
      .bind(ev.caption)
      .bind(ev.composed_prompt)
      .bind(ev.variant)
      .bind(ev.generation_id)
      .bind(ev.attempts)
      .bind(ev.last_failure)
      .bind(ev.llm_attempts)
      .bind(ev.gateway_errors)
      .fetch_one(**connection);
}

asio::awaitable<std::expected<void, Error>> record(Pool pool, ChatVisionEventInsert ev) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done =
      co_await query("INSERT INTO engine.chat_vision_events (user_id, session_id, message_id, "
                     "status, image_url, vision, generation_id, attempts, last_failure, "
                     "llm_attempts, gateway_errors) VALUES ($1,$2,$3,$4,$5,$6,$7,$8,$9,$10,$11)")
          .bind(ev.user_id)
          .bind(ev.session_id)
          .bind(ev.message_id)
          .bind(ev.status)
          .bind(ev.image_url)
          .bind(ev.vision)
          .bind(ev.generation_id)
          .bind(ev.attempts)
          .bind(ev.last_failure)
          .bind(ev.llm_attempts)
          .bind(ev.gateway_errors)
          .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

} // namespace eros::store::repo::image_events
