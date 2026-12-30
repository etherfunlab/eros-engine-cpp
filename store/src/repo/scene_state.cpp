// SPDX-License-Identifier: MIT
#include "eros/store/repo/scene_state.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/session_archive.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

namespace eros::store::repo::scene_state {

namespace {

namespace asio = boost::asio;

asio::awaitable<std::expected<bool, Error>>
upsert_place_on(Connection* connection, core::Uuid instance_id, std::string place,
                std::optional<core::Uuid> driving_message) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto written =
      co_await query(
          "INSERT INTO engine.chat_scene_state (instance_id, place, place_at, place_turn_at) "
          "VALUES ($1, $2, now(), COALESCE((SELECT sent_at FROM engine.chat_messages WHERE id = "
          "$3), now())) ON CONFLICT (instance_id) DO UPDATE SET place = EXCLUDED.place, place_at = "
          "EXCLUDED.place_at, place_turn_at = EXCLUDED.place_turn_at WHERE "
          "engine.chat_scene_state.place_turn_at IS NULL OR engine.chat_scene_state.place_turn_at "
          "<= EXCLUDED.place_turn_at")
          .bind(instance_id)
          .bind(place)
          .bind(driving_message)
          .execute(*connection);
  if (!written) {
    co_return std::unexpected(std::move(written.error()));
  }
  co_return *written > 0;
}

} // namespace

asio::awaitable<std::expected<SceneBefore, Error>> before(Pool pool, core::Uuid instance_id,
                                                          std::optional<core::Uuid> driving_message,
                                                          core::Timestamp now) {
  using Columns = std::tuple<std::optional<std::string>, std::int64_t, std::optional<std::string>,
                             std::optional<std::string>, std::optional<std::string>, std::int64_t>;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row = co_await query_as<Columns>(
                 "WITH m AS ( SELECT COALESCE((SELECT sent_at FROM engine.chat_messages WHERE "
                 "id = $2), $3) AS t ) SELECT CASE WHEN s.place_turn_at < m.t THEN s.place END, "
                 "GREATEST(floor(extract(epoch FROM (m.t - s.place_at)))::bigint, 0), CASE WHEN "
                 "s.outfit_turn_at < m.t THEN s.outfit END, s.outfit_source, s.outfit_wear, "
                 "GREATEST(floor(extract(epoch FROM (m.t - s.outfit_at)))::bigint, 0) FROM "
                 "engine.chat_scene_state s, m WHERE s.instance_id = $1")
                 .bind(instance_id)
                 .bind(driving_message)
                 .bind(now)
                 .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return SceneBefore{};
  }
  auto& [place, place_age, outfit, source, wear, outfit_age] = **row;
  SceneBefore scene;
  if (place) {
    scene.place = StoredPlace{.place = std::move(*place), .seconds_ago = place_age};
  }
  if (outfit) {
    scene.outfit = StoredOutfit{
        .clothing = std::move(*outfit),
        .source = std::move(source),
        .wear = std::move(wear),
        .seconds_ago = outfit_age,
    };
  }
  co_return scene;
}

asio::awaitable<std::expected<bool, Error>>
set_place_if_live(Pool pool, core::Uuid live_session_id, core::Uuid instance_id, std::string place,
                  std::optional<core::Uuid> driving_message) {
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
  auto live = co_await session_archive::lock_live_session(**connection, live_session_id);
  if (!live) {
    co_return std::unexpected(std::move(live.error()));
  }
  if (!*live) {
    co_return false;
  }
  auto written =
      co_await upsert_place(**connection, instance_id, std::move(place), driving_message);
  if (!written) {
    co_return std::unexpected(std::move(written.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return *written;
}

asio::awaitable<std::expected<bool, Error>>
set_outfit_if_live(Pool pool, core::Uuid live_session_id, core::Uuid instance_id,
                   OutfitWrite outfit, std::optional<core::Uuid> driving_message) {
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
  auto live = co_await session_archive::lock_live_session(**connection, live_session_id);
  if (!live) {
    co_return std::unexpected(std::move(live.error()));
  }
  if (!*live) {
    co_return false;
  }
  auto written =
      co_await query(
          "INSERT INTO engine.chat_scene_state (instance_id, outfit, outfit_source, outfit_wear, "
          "outfit_at, outfit_turn_at) VALUES ($1, $2, $3, $4, now(), COALESCE((SELECT sent_at FROM "
          "engine.chat_messages WHERE id = $5), now())) ON CONFLICT (instance_id) DO UPDATE SET "
          "outfit = EXCLUDED.outfit, outfit_source = EXCLUDED.outfit_source, outfit_wear = "
          "EXCLUDED.outfit_wear, outfit_at = EXCLUDED.outfit_at, outfit_turn_at = "
          "EXCLUDED.outfit_turn_at WHERE engine.chat_scene_state.outfit_turn_at IS NULL OR "
          "engine.chat_scene_state.outfit_turn_at <= EXCLUDED.outfit_turn_at")
          .bind(instance_id)
          .bind(outfit.clothing)
          .bind(outfit.source)
          .bind(outfit.wear)
          .bind(driving_message)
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

asio::awaitable<std::expected<bool, Error>>
upsert_place(Connection& connection, core::Uuid instance_id, std::string place,
             std::optional<core::Uuid> driving_message) {
  return upsert_place_on(&connection, instance_id, std::move(place), driving_message);
}

} // namespace eros::store::repo::scene_state
