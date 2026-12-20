// SPDX-License-Identifier: MIT
#include "eros/store/repo/episode.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::episode {

namespace {

namespace asio = boost::asio;

constexpr std::string_view COLUMNS = "id, instance_id, summary, started_at, ended_at, "
                                     "first_message_id, last_message_id, folded, generation_id, "
                                     "created_at";

} // namespace

std::expected<EpisodeRow, Error> from_row(const Row& row, std::type_identity<EpisodeRow> /*type*/) {
  RowReader r{row};
  return r.finish(EpisodeRow{
      .id = r.get<core::Uuid>("id"),
      .instance_id = r.get<core::Uuid>("instance_id"),
      .summary = r.get<std::string>("summary"),
      .started_at = r.get<core::Timestamp>("started_at"),
      .ended_at = r.get<core::Timestamp>("ended_at"),
      .first_message_id = r.get<std::optional<core::Uuid>>("first_message_id"),
      .last_message_id = r.get<std::optional<core::Uuid>>("last_message_id"),
      .folded = r.get<bool>("folded"),
      .generation_id = r.get<std::optional<std::string>>("generation_id"),
      .created_at = r.get<core::Timestamp>("created_at"),
  });
}

asio::awaitable<std::expected<std::vector<EpisodeRow>, Error>>
recent(Pool pool, core::Uuid instance_id, std::int64_t n) {
  std::string sql = std::format("SELECT {} FROM engine.relationship_episodes WHERE instance_id = "
                                "$1 ORDER BY ended_at DESC, id DESC LIMIT $2",
                                COLUMNS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows = co_await query_as<EpisodeRow>(std::move(sql))
                  .bind(instance_id)
                  .bind(n)
                  .fetch_all(**connection);
  if (rows) {
    std::ranges::reverse(*rows);
  }
  co_return rows;
}

} // namespace eros::store::repo::episode
