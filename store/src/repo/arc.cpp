// SPDX-License-Identifier: MIT
#include "eros/store/repo/arc.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

namespace eros::store::repo::arc {

namespace asio = boost::asio;

std::expected<ArcRow, Error> from_row(const Row& row, std::type_identity<ArcRow> /*type*/) {
  RowReader r{row};
  return r.finish(ArcRow{
      .instance_id = r.get<core::Uuid>("instance_id"),
      .opening = r.get<std::string>("opening"),
      .arc = r.get<std::string>("arc"),
      .previous_arc = r.get<std::optional<std::string>>("previous_arc"),
      .folded_through = r.get<core::Timestamp>("folded_through"),
      .updated_at = r.get<core::Timestamp>("updated_at"),
  });
}

asio::awaitable<std::expected<std::optional<ArcRow>, Error>> load(Pool pool,
                                                                  core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ArcRow>(
      "SELECT instance_id, opening, arc, previous_arc, folded_through, updated_at FROM "
      "engine.relationship_arcs WHERE instance_id = $1")
      .bind(instance_id)
      .fetch_optional(**connection);
}

} // namespace eros::store::repo::arc
