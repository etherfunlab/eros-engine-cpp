// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `session_archive.rs`: whether a session is live, with or without holding its row, and
// the soft delete of a relationship's sessions.

#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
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

// `archive_relationship`: archive every session the user holds with the instance, end a date under
// way and delete the relationship's state, in one transaction; the transcript, the profile-layer
// memories and the persona's own life stay. The sessions this call archived, so a repeat gives 0.
boost::asio::awaitable<std::expected<std::uint64_t, Error>>
archive_relationship(Pool pool, core::Uuid user_id, core::Uuid instance_id);

} // namespace eros::store::repo::session_archive
