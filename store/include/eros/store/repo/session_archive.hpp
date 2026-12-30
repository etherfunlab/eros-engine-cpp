// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `session_archive.rs`: whether a session is live, with or without holding its row.

#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>

namespace eros::store::repo::session_archive {

// `lock_live_session`: whether `session_id` is known, not archived and its owner not erased,
// holding its row `FOR SHARE` for the rest of the caller's transaction when it is. Inside the
// caller's transaction, which it neither begins nor commits; the connection must outlive the
// returned operation.
boost::asio::awaitable<std::expected<bool, Error>> lock_live_session(Connection& connection,
                                                                     core::Uuid session_id);

// `is_live`: `lock_live_session`'s answer without the lock.
boost::asio::awaitable<std::expected<bool, Error>> is_live(Pool pool, core::Uuid session_id);

} // namespace eros::store::repo::session_archive
