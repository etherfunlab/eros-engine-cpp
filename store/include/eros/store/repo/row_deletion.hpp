// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `RowDeletionRepo` (`row_deletion.rs`): row tombstones (`engine.row_deletions`), one
// per profile memory or ledger fact its owner deleted, ids only.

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
#include <vector>

namespace eros::store::repo::row_deletion {

// The kind of row a tombstone stands for.
inline constexpr std::string_view KIND_MEMORY = "memory";
inline constexpr std::string_view KIND_FACT = "fact";

// `RowDeletion`.
struct RowDeletion {
  std::string kind;
  core::Uuid id;
  core::Timestamp deleted_at;

  bool operator==(const RowDeletion&) const = default;
};

std::expected<RowDeletion, Error> from_row(const Row& row, std::type_identity<RowDeletion> type);

// `insert_in_tx`: record a deleted row inside the transaction that deletes it. The connection must
// outlive the returned operation.
boost::asio::awaitable<std::expected<void, Error>>
insert_in_tx(Connection& connection, std::string_view kind, core::Uuid id);

// `insert_many_in_tx`: the same for several rows of one kind. `ids` is read before the
// function returns.
boost::asio::awaitable<std::expected<void, Error>>
insert_many_in_tx(Connection& connection, std::string_view kind,
                  const std::vector<core::Uuid>& ids);

// `list_changes`: at most `limit` tombstones strictly after `(since, after_id)`, in
// `(deleted_at, id)` order.
boost::asio::awaitable<std::expected<std::vector<RowDeletion>, Error>>
list_changes(Pool pool, core::Timestamp since, core::Uuid after_id, std::int64_t limit);

} // namespace eros::store::repo::row_deletion
