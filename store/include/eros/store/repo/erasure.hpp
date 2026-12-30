// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `ErasureRepo` (`erasure.rs`): erasing what the engine derived about one user, and the
// tombstones (`engine.user_erasures`), one per erased user. Every write that derives something
// about a user checks the tombstone and writes nothing for an erased one.

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <map>
#include <string_view>
#include <type_traits>
#include <vector>

namespace eros::store::repo::erasure {

// `ErasureRow`.
struct ErasureRow {
  core::Uuid user_id;
  core::Timestamp erased_at;

  bool operator==(const ErasureRow&) const = default;
};

std::expected<ErasureRow, Error> from_row(const Row& row, std::type_identity<ErasureRow> type);

// `EraseReport`: what one `erase_user` did, by bare table name. Every table the erasure covers is
// there, with 0 when it had nothing to do.
struct EraseReport {
  core::Timestamp erased_at;
  // Rows removed.
  std::map<std::string_view, std::int64_t> deleted;
  // Rows kept and emptied of content.
  std::map<std::string_view, std::int64_t> blanked;
};

// `erase_user`: commit the user's tombstone, then, in a second transaction, lock the user's session
// rows, delete the derived rows, blank the audit rows and move `erased_at` forward. The lock waits
// for a write holding `session_archive::lock_live_session`, so the deletes take what it left. When
// the second transaction fails the tombstone stays, and a repeat call completes the erasure.
boost::asio::awaitable<std::expected<EraseReport, Error>> erase_user(Pool pool, core::Uuid user_id);

// `list_changes`: at most `limit` tombstones strictly after `(since, after_user)`, in
// `(erased_at, user_id)` order.
boost::asio::awaitable<std::expected<std::vector<ErasureRow>, Error>>
list_changes(Pool pool, core::Timestamp since, core::Uuid after_user, std::int64_t limit);

} // namespace eros::store::repo::erasure
