// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `ActivityRepo` (`activity.rs`): a date the user invites the persona to, one row each
// in `engine.activities`, played in a sub-session of its own. The `on_a_date` event is the only
// record of when the date starts and ends.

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
#include <string_view>
#include <type_traits>

namespace eros::store::repo::activity {

// `ActivityStatus`: where a date stands; derived, never stored.
enum class ActivityStatus : std::uint8_t { Ongoing, Ended, Settled };

std::string_view as_str(ActivityStatus self);

// `ActivityRecord`. `session_id` is the parent, `sub_session_id` where the date is played;
// `message_id` is the invitation and `event_id` the `on_a_date` event, none once its row is gone;
// `started_at` and `ends_at` are the event's.
struct ActivityRecord {
  core::Uuid id;
  core::Uuid session_id;
  core::Uuid sub_session_id;
  std::optional<core::Uuid> message_id;
  std::optional<core::Uuid> event_id;
  std::string duration;
  std::string place;
  std::string content;
  std::optional<core::Timestamp> started_at;
  std::optional<core::Timestamp> ends_at;
  std::optional<core::Timestamp> settle_claimed_at;
  std::optional<core::Timestamp> settled_at;
  core::Timestamp created_at;

  // Settled once `settled_at` is set; otherwise ongoing while the event has not ended, else ended,
  // a missing event included.
  [[nodiscard]] ActivityStatus status_at(core::Timestamp now) const;

  bool operator==(const ActivityRecord&) const = default;
};

std::expected<ActivityRecord, Error> from_row(const Row& row,
                                              std::type_identity<ActivityRecord> type);

// `date_on`: whether a date of the instance has not ended at `now`, one that starts after `now`
// included; the date `invitation` opened does not count.
boost::asio::awaitable<std::expected<bool, Error>> date_on(Pool pool, core::Uuid instance_id,
                                                           std::optional<core::Uuid> invitation,
                                                           core::Timestamp now);

// `by_sub_session`: the date played in `sub_session_id`.
boost::asio::awaitable<std::expected<std::optional<ActivityRecord>, Error>>
by_sub_session(Pool pool, core::Uuid sub_session_id);

// `unsettled_for_instance`: the instance's newest date not yet settled, through its parent
// session; an archived parent holds none.
boost::asio::awaitable<std::expected<std::optional<ActivityRecord>, Error>>
unsettled_for_instance(Pool pool, core::Uuid instance_id);

// `returned_from`: the date the persona is back from in the parent `session_id` at `at`, the
// newest that ended by `at`, until her first line with text after it.
boost::asio::awaitable<std::expected<std::optional<ActivityRecord>, Error>>
returned_from(Pool pool, core::Uuid session_id, core::Timestamp at);

} // namespace eros::store::repo::activity
