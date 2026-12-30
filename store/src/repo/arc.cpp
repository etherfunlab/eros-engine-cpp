// SPDX-License-Identifier: MIT
#include "eros/store/repo/arc.hpp"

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

asio::awaitable<std::expected<bool, Error>>
replace_if_live(Pool pool, core::Uuid instance_id, std::optional<std::string> opening,
                std::string arc, core::Timestamp folded_through,
                std::optional<std::string> generation_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  std::expected<std::uint64_t, Error> written;
  if (opening) {
    written = co_await query(
                  "INSERT INTO engine.relationship_arcs (instance_id, opening, arc, "
                  "folded_through, generation_id) SELECT $1::uuid, $2::text, $3::text, "
                  "$4::timestamptz, $5::text WHERE EXISTS (SELECT 1 FROM "
                  "engine.relationship_scan_state WHERE instance_id = $1 FOR KEY SHARE) ON "
                  "CONFLICT (instance_id) DO UPDATE SET previous_arc   = relationship_arcs.arc, "
                  "arc            = EXCLUDED.arc, folded_through = EXCLUDED.folded_through, "
                  "generation_id  = EXCLUDED.generation_id, updated_at     = now()")
                  .bind(instance_id)
                  .bind(*opening)
                  .bind(arc)
                  .bind(folded_through)
                  .bind(generation_id)
                  .execute(**connection);
  } else {
    written = co_await query("UPDATE engine.relationship_arcs SET previous_arc   = arc, arc        "
                             "    = $2, folded_through = $3, generation_id  = $4, updated_at     = "
                             "now() WHERE instance_id = $1 AND EXISTS (SELECT 1 FROM "
                             "engine.relationship_scan_state WHERE instance_id = $1 FOR KEY SHARE)")
                  .bind(instance_id)
                  .bind(arc)
                  .bind(folded_through)
                  .bind(generation_id)
                  .execute(**connection);
  }
  if (!written) {
    co_return std::unexpected(std::move(written.error()));
  }
  if (!opening && *written == 0) {
    auto live =
        co_await query_scalar<bool>("SELECT EXISTS (SELECT 1 FROM engine.relationship_scan_state "
                                    "WHERE instance_id = $1 FOR KEY SHARE)")
            .bind(instance_id)
            .fetch_one(**connection);
    if (!live) {
      co_return std::unexpected(std::move(live.error()));
    }
    if (*live) {
      co_return std::unexpected(
          Error{.kind = ErrorKind::Protocol, .message = "opening required on first arc"});
    }
  }
  co_return *written > 0;
}

} // namespace eros::store::repo::arc
