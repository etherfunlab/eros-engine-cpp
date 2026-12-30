// SPDX-License-Identifier: MIT
#include "eros/store/repo/row_deletion.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::row_deletion {

namespace {

namespace asio = boost::asio;

asio::awaitable<std::expected<void, Error>> run(Connection* connection, Query insert) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto inserted = co_await std::move(insert).execute(*connection);
  if (!inserted) {
    co_return std::unexpected(std::move(inserted.error()));
  }
  co_return std::expected<void, Error>{};
}

} // namespace

std::expected<RowDeletion, Error> from_row(const Row& row,
                                           std::type_identity<RowDeletion> /*type*/) {
  RowReader r{row};
  return r.finish(RowDeletion{
      .kind = r.get<std::string>("kind"),
      .id = r.get<core::Uuid>("id"),
      .deleted_at = r.get<core::Timestamp>("deleted_at"),
  });
}

asio::awaitable<std::expected<void, Error>> insert_in_tx(Connection& connection,
                                                         std::string_view kind, core::Uuid id) {
  return run(
      &connection,
      query("INSERT INTO engine.row_deletions (kind, id) VALUES ($1, $2)").bind(kind).bind(id));
}

asio::awaitable<std::expected<void, Error>> insert_many_in_tx(Connection& connection,
                                                              std::string_view kind,
                                                              const std::vector<core::Uuid>& ids) {
  return run(&connection,
             query("INSERT INTO engine.row_deletions (kind, id) SELECT $1, unnest($2::uuid[])")
                 .bind(kind)
                 .bind(ids));
}

asio::awaitable<std::expected<std::vector<RowDeletion>, Error>>
list_changes(Pool pool, core::Timestamp since, core::Uuid after_id, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<RowDeletion>(
      "SELECT kind, id, deleted_at FROM engine.row_deletions WHERE (deleted_at, id) > ($1, $2) "
      "ORDER BY deleted_at, id LIMIT $3")
      .bind(since)
      .bind(after_id)
      .bind(limit)
      .fetch_all(**connection);
}

} // namespace eros::store::repo::row_deletion
