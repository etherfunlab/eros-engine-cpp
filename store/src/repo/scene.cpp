// SPDX-License-Identifier: MIT
#include "eros/store/repo/scene.hpp"

#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/scene_state.hpp"
#include "eros/store/repo/session_archive.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <string>
#include <utility>

namespace eros::store::repo::scene {

namespace {

namespace asio = boost::asio;

// The one INSERT behind `record` and `record_if_live`.
asio::awaitable<std::expected<core::Uuid, Error>> insert(Connection* connection,
                                                         SceneEventInsert row) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await query_scalar<core::Uuid>(
      "INSERT INTO engine.chat_scene_events (instance_id, session_id, message_id, role, status, "
      "scene, payload, generation_id, llm_attempts, gateway_errors) VALUES "
      "($1,$2,$3,$4,$5,$6,$7,$8,$9,$10) RETURNING id")
      .bind(row.instance_id)
      .bind(row.session_id)
      .bind(row.message_id)
      .bind(row.role)
      .bind(row.status)
      .bind(row.scene)
      .bind(row.payload)
      .bind(row.generation_id)
      .bind(row.llm_attempts)
      .bind(row.gateway_errors)
      .fetch_one(*connection);
}

} // namespace

asio::awaitable<std::expected<core::Uuid, Error>> record(Pool pool, SceneEventInsert row) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await insert(&**connection, std::move(row));
}

asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
record_if_live(Pool pool, core::Uuid live_session_id, SceneEventInsert row,
               std::optional<std::string> place) {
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
    co_return std::optional<core::Uuid>{};
  }
  const core::Uuid instance_id = row.instance_id;
  const std::optional<core::Uuid> message_id = row.message_id;
  auto id = co_await insert(&**connection, std::move(row));
  if (!id) {
    co_return std::unexpected(std::move(id.error()));
  }
  if (place) {
    // False when a later turn holds the place: the row is kept all the same.
    auto written = co_await scene_state::upsert_place(**connection, instance_id, std::move(*place),
                                                      message_id);
    if (!written) {
      co_return std::unexpected(std::move(written.error()));
    }
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return *id;
}

} // namespace eros::store::repo::scene
