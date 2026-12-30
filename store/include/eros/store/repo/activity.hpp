// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `ActivityRepo` (`activity.rs`): a date the user invites the persona to, one row each
// in `engine.activities`, played in a sub-session of its own. The `on_a_date` event is the only
// record of when the date starts and ends.

#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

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

// `ActivityRecord::duration()`: the stored `duration`; the column's CHECK admits `short` and `mid`
// only.
core::DateDuration duration_of(const ActivityRecord& self);

// `NewActivity`: a date to open. `user_id` and `instance_id` are the parent session's; `message_id`
// is the invitation, a user row of the parent.
struct NewActivity {
  core::Uuid session_id;
  core::Uuid user_id;
  core::Uuid instance_id;
  core::Uuid message_id;
  core::DateDuration duration = core::DateDuration::Short;
  std::string place;
  std::string content;
};

// `SettleClaim`: what a settlement claim found.
struct SettleClaim {
  // The caller now holds the claim and settles.
  struct Claimed {
    ActivityRecord activity;
    bool operator==(const Claimed&) const = default;
  };
  // Another caller holds a live claim.
  struct Held {
    bool operator==(const Held&) const = default;
  };
  // Already settled; the stored row.
  struct Settled {
    ActivityRecord activity;
    bool operator==(const Settled&) const = default;
  };

  std::variant<Claimed, Held, Settled> value;

  bool operator==(const SettleClaim&) const = default;
};

// `accept`: open the date for an accepted invitation, in one transaction: her answer on the
// invitation row, then, under the instance's lock and with the parent held live, the sub-session,
// the `on_a_date` event and the activity row. The event starts at her reply's `sent_at` (`now`
// without one) and ends any incident under way. An invitation that already has its date gets that
// date back. None, with nothing written but her answer, while a date of the instance has not ended
// at `now` or once the parent is archived.
boost::asio::awaitable<std::expected<std::optional<ActivityRecord>, Error>>
accept(Pool pool, NewActivity a, core::Timestamp now);

// `date_on`: whether a date of the instance has not ended at `now`, one that starts after `now`
// included; the date `invitation` opened does not count.
boost::asio::awaitable<std::expected<bool, Error>> date_on(Pool pool, core::Uuid instance_id,
                                                           std::optional<core::Uuid> invitation,
                                                           core::Timestamp now);

// `date_on` inside the caller's transaction, so a writer reads it under the instance's lock. The
// connection must outlive the returned operation.
boost::asio::awaitable<std::expected<bool, Error>> date_on(Connection& connection,
                                                           core::Uuid instance_id,
                                                           std::optional<core::Uuid> invitation,
                                                           core::Timestamp now);

// `get`: one date by id.
boost::asio::awaitable<std::expected<std::optional<ActivityRecord>, Error>> get(Pool pool,
                                                                                core::Uuid id);

// `by_sub_session`: the date played in `sub_session_id`.
boost::asio::awaitable<std::expected<std::optional<ActivityRecord>, Error>>
by_sub_session(Pool pool, core::Uuid sub_session_id);

// `unsettled_for_instance`: the instance's newest date not yet settled, through its parent
// session; an archived parent holds none.
boost::asio::awaitable<std::expected<std::optional<ActivityRecord>, Error>>
unsettled_for_instance(Pool pool, core::Uuid instance_id);

// `by_message_ids`: the dates whose invitation is one of `ids`, oldest first, each with what its
// settlement event committed; none before settlement, or when it wrote none.
boost::asio::awaitable<std::expected<
    std::vector<std::pair<ActivityRecord, std::optional<affinity::EventDeltas>>>, Error>>
by_message_ids(Pool pool, std::vector<core::Uuid> ids);

// `returned_from`: the date the persona is back from in the parent `session_id` at `at`, the
// newest that ended by `at`, until her first line with text after it.
boost::asio::awaitable<std::expected<std::optional<ActivityRecord>, Error>>
returned_from(Pool pool, core::Uuid session_id, core::Timestamp at);

// `end_early`: move the end of a date still on to `now`. False when it has ended already, has not
// started, or has no event.
boost::asio::awaitable<std::expected<bool, Error>> end_early(Pool pool, core::Uuid id,
                                                             core::Timestamp now);

// `claim_settlement`: take the settlement of `id` at `now`; a claim older than `stale` counts as
// abandoned and is taken over. A missing activity is `RowNotFound`.
boost::asio::awaitable<std::expected<SettleClaim, Error>>
claim_settlement(Pool pool, core::Uuid id, core::Timestamp now, core::Duration stale);

// `release_claim`: give back the claim taken at `claimed_at`. A claim taken over since, or a
// settled date, is left as it is.
boost::asio::awaitable<std::expected<void, Error>> release_claim(Pool pool, core::Uuid id,
                                                                 core::Timestamp claimed_at);

// `transcript`: the newest `limit` rows of the sub-session, oldest first, and how many earlier
// rows were left out.
boost::asio::awaitable<
    std::expected<std::pair<std::vector<chat::ChatMessage>, std::int64_t>, Error>>
transcript(Pool pool, core::Uuid sub_session_id, std::int64_t limit);

// `substantive_turns`: the sub-session's user rows with text that have a reply with text.
boost::asio::awaitable<std::expected<std::int64_t, Error>>
substantive_turns(Pool pool, core::Uuid sub_session_id);

// `mark_settled_in_tx`: stamp the date settled inside the caller's transaction; a repeat leaves
// the first stamp. The connection must outlive the returned operation.
boost::asio::awaitable<std::expected<void, Error>>
mark_settled_in_tx(Connection& connection, core::Uuid id, core::Timestamp now);

} // namespace eros::store::repo::activity
