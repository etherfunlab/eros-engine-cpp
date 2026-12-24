// SPDX-License-Identifier: MIT
#include "eros/store/repo/activity.hpp"

#include "eros/core/events.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace eros::store::repo::activity {

namespace {

namespace asio = boost::asio;

// An activity's columns, in `ActivityRecord` order; `started_at` and `ends_at` come from the
// event.
constexpr std::string_view COLUMNS =
    "a.id, a.session_id, a.sub_session_id, a.message_id, a.event_id, a.duration, a.place, "
    "a.content, e.started_at, e.ends_at, a.settle_claimed_at, a.settled_at, a.created_at";

// `LEFT JOIN`: an activity whose event row is gone still reads, as ended.
constexpr std::string_view FROM =
    "engine.activities a LEFT JOIN engine.persona_events e ON e.id = a.event_id";

std::string select(std::string_view tail) {
  return std::format("SELECT {} FROM {} {}", COLUMNS, FROM, tail);
}

// One optional record of `sql`, bound to `id` and, when given, `at`.
asio::awaitable<std::expected<std::optional<ActivityRecord>, Error>>
fetch(Pool pool, std::string sql, core::Uuid id, std::optional<core::Timestamp> at) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto q = query_as<ActivityRecord>(std::move(sql));
  q = std::move(q).bind(id);
  if (at) {
    q = std::move(q).bind(*at);
  }
  co_return co_await std::move(q).fetch_optional(**connection);
}

} // namespace

std::string_view as_str(ActivityStatus self) {
  switch (self) {
  case ActivityStatus::Ongoing:
    return "ongoing";
  case ActivityStatus::Ended:
    return "ended";
  case ActivityStatus::Settled:
    return "settled";
  }
  return {};
}

ActivityStatus ActivityRecord::status_at(core::Timestamp now) const {
  if (settled_at) {
    return ActivityStatus::Settled;
  }
  if (ends_at && *ends_at > now) {
    return ActivityStatus::Ongoing;
  }
  return ActivityStatus::Ended;
}

std::expected<ActivityRecord, Error> from_row(const Row& row,
                                              std::type_identity<ActivityRecord> /*type*/) {
  RowReader r{row};
  return r.finish(ActivityRecord{
      .id = r.get<core::Uuid>("id"),
      .session_id = r.get<core::Uuid>("session_id"),
      .sub_session_id = r.get<core::Uuid>("sub_session_id"),
      .message_id = r.get<std::optional<core::Uuid>>("message_id"),
      .event_id = r.get<std::optional<core::Uuid>>("event_id"),
      .duration = r.get<std::string>("duration"),
      .place = r.get<std::string>("place"),
      .content = r.get<std::string>("content"),
      .started_at = r.get<std::optional<core::Timestamp>>("started_at"),
      .ends_at = r.get<std::optional<core::Timestamp>>("ends_at"),
      .settle_claimed_at = r.get<std::optional<core::Timestamp>>("settle_claimed_at"),
      .settled_at = r.get<std::optional<core::Timestamp>>("settled_at"),
      .created_at = r.get<core::Timestamp>("created_at"),
  });
}

asio::awaitable<std::expected<bool, Error>> date_on(Pool pool, core::Uuid instance_id,
                                                    std::optional<core::Uuid> invitation,
                                                    core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<bool>(
      "SELECT EXISTS ( SELECT 1 FROM engine.persona_events e WHERE e.instance_id = $1 AND e.kind "
      "= $2 AND e.ends_at > $3 AND NOT EXISTS (SELECT 1 FROM engine.activities a WHERE "
      "a.event_id = e.id AND a.message_id = $4))")
      .bind(instance_id)
      .bind(core::as_str(core::EventKind::OnADate))
      .bind(now)
      .bind(invitation)
      .fetch_one(**connection);
}

asio::awaitable<std::expected<std::optional<ActivityRecord>, Error>>
by_sub_session(Pool pool, core::Uuid sub_session_id) {
  return fetch(std::move(pool), select("WHERE a.sub_session_id = $1"), sub_session_id,
               std::nullopt);
}

asio::awaitable<std::expected<std::optional<ActivityRecord>, Error>>
unsettled_for_instance(Pool pool, core::Uuid instance_id) {
  return fetch(std::move(pool),
               std::format("SELECT {} FROM {} JOIN engine.chat_sessions s ON s.id = a.session_id "
                           "WHERE s.instance_id = $1 AND NOT s.archived AND a.settled_at IS NULL "
                           "ORDER BY a.created_at DESC, a.id DESC LIMIT 1",
                           COLUMNS, FROM),
               instance_id, std::nullopt);
}

asio::awaitable<std::expected<std::optional<ActivityRecord>, Error>>
returned_from(Pool pool, core::Uuid session_id, core::Timestamp at) {
  return fetch(std::move(pool),
               select("WHERE a.session_id = $1 AND e.ends_at <= $2 AND NOT EXISTS ( SELECT 1 FROM "
                      "engine.chat_messages m WHERE m.session_id = a.session_id AND m.role = "
                      "'assistant' AND btrim(m.content) <> '' AND m.sent_at > e.ends_at AND "
                      "m.sent_at <= $2) ORDER BY e.ends_at DESC LIMIT 1"),
               session_id, at);
}

} // namespace eros::store::repo::activity
