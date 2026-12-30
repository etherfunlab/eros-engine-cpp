// SPDX-License-Identifier: MIT
#include "eros/store/repo/scene_state.hpp"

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

namespace eros::store::repo::scene_state {

namespace asio = boost::asio;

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

} // namespace eros::store::repo::scene_state
