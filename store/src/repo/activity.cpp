// SPDX-License-Identifier: MIT
#include "eros/store/repo/activity.hpp"

#include "eros/core/events.hpp"
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/events.hpp"
#include "eros/store/repo/session_archive.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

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

// `ReceiptRow`: a date and its settlement event's columns, as `by_message_ids` reads them.
struct ReceiptRow {
  ActivityRecord activity;
  std::optional<core::Value> effective_deltas;
  std::optional<core::Value> effective_line_deltas;
  std::optional<core::Value> label_changes;
};

std::expected<ReceiptRow, Error> from_row(const Row& row, std::type_identity<ReceiptRow> /*type*/) {
  RowReader r{row};
  return r.finish(ReceiptRow{
      .activity = r.flatten<ActivityRecord>(),
      .effective_deltas = r.get<std::optional<core::Value>>("effective_deltas"),
      .effective_line_deltas = r.get<std::optional<core::Value>>("effective_line_deltas"),
      .label_changes = r.get<std::optional<core::Value>>("label_changes"),
  });
}

asio::awaitable<std::expected<bool, Error>> date_under_way(Connection* connection,
                                                           core::Uuid instance_id,
                                                           std::optional<core::Uuid> invitation,
                                                           core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await query_scalar<bool>(
      "SELECT EXISTS ( SELECT 1 FROM engine.persona_events e WHERE e.instance_id = $1 AND e.kind = "
      "$2 AND e.ends_at > $3 AND NOT EXISTS (SELECT 1 FROM engine.activities a WHERE a.event_id = "
      "e.id AND a.message_id = $4))")
      .bind(instance_id)
      .bind(core::as_str(core::EventKind::OnADate))
      .bind(now)
      .bind(invitation)
      .fetch_one(*connection);
}

asio::awaitable<std::expected<void, Error>> mark_settled(Connection* connection, core::Uuid id,
                                                         core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto stamped =
      co_await query(
          "UPDATE engine.activities SET settled_at = $2 WHERE id = $1 AND settled_at IS NULL")
          .bind(id)
          .bind(now)
          .execute(*connection);
  if (!stamped) {
    co_return std::unexpected(std::move(stamped.error()));
  }
  co_return std::expected<void, Error>{};
}

// What `accept` writes once the invitation has no date and the instance none under way: the
// sub-session, the event and the activity row. The new row.
asio::awaitable<std::expected<ActivityRecord, Error>>
open_date(Connection* connection, NewActivity a, core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto replied = co_await query_scalar<std::optional<core::Timestamp>>(
                     "SELECT max(sent_at) FROM engine.chat_messages WHERE user_message_id = $1 AND "
                     "role = 'assistant'")
                     .bind(a.message_id)
                     .fetch_one(*connection);
  if (!replied) {
    co_return std::unexpected(std::move(replied.error()));
  }
  const core::Timestamp started_at = replied->value_or(now);
  auto sub_session_id = co_await query_scalar<core::Uuid>(
                            "INSERT INTO engine.chat_sessions (user_id, instance_id, channel, "
                            "metadata) VALUES ($1, $2, 'activity', '{}'::jsonb) RETURNING id")
                            .bind(a.user_id)
                            .bind(a.instance_id)
                            .fetch_one(*connection);
  if (!sub_session_id) {
    co_return std::unexpected(std::move(sub_session_id.error()));
  }
  auto event = co_await events::insert_preempting_in_tx(
      *connection, events::NewEvent{
                       .instance_id = a.instance_id,
                       .session_id = a.session_id,
                       .event_key = std::format("activity:{}", a.message_id.to_string()),
                       .kind = core::EventKind::OnADate,
                       .started_at = started_at,
                       .ends_at = started_at + core::Duration::hours(core::hours(a.duration)),
                   });
  if (!event) {
    co_return std::unexpected(std::move(event.error()));
  }
  auto id = co_await query_scalar<core::Uuid>(
                "INSERT INTO engine.activities (session_id, sub_session_id, message_id, event_id, "
                "duration, place, content) VALUES ($1, $2, $3, $4, $5, $6, $7) RETURNING id")
                .bind(a.session_id)
                .bind(*sub_session_id)
                .bind(a.message_id)
                .bind(event->id)
                .bind(core::as_str(a.duration))
                .bind(a.place)
                .bind(a.content)
                .fetch_one(*connection);
  if (!id) {
    co_return std::unexpected(std::move(id.error()));
  }
  co_return co_await query_as<ActivityRecord>(select("WHERE a.id = $1"))
      .bind(*id)
      .fetch_one(*connection);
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

core::DateDuration duration_of(const ActivityRecord& self) {
  return core::DateDuration_parse(self.duration).value_or(core::DateDuration::Short);
}

asio::awaitable<std::expected<std::optional<ActivityRecord>, Error>>
accept(Pool pool, NewActivity a, core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An early return past `begin` returns the connection inside the transaction: the pool closes
  // it and the server rolls the transaction back, as dropping sqlx's `Transaction` does.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  // The instance's lock first and the parent's row second, the order of every writer that holds
  // both.
  auto locked = co_await events::lock_instance(**connection, a.instance_id);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  auto live = co_await session_archive::lock_live_session(**connection, a.session_id);
  if (!live) {
    co_return std::unexpected(std::move(live.error()));
  }
  auto answered =
      co_await query(
          "UPDATE engine.chat_messages SET metadata = jsonb_set(metadata, '{action,response}', "
          "to_jsonb('accept'::text)) WHERE id = $1 AND metadata ? 'action'")
          .bind(a.message_id)
          .execute(**connection);
  if (!answered) {
    co_return std::unexpected(std::move(answered.error()));
  }
  std::optional<ActivityRecord> opened;
  if (*live) {
    // A second driver of the same turn waits at the instance's lock above and then finds the
    // first's row here.
    auto existing = co_await query_as<ActivityRecord>(select("WHERE a.message_id = $1"))
                        .bind(a.message_id)
                        .fetch_optional(**connection);
    if (!existing) {
      co_return std::unexpected(std::move(existing.error()));
    }
    opened = std::move(*existing);
    if (!opened) {
      auto on = co_await date_under_way(&**connection, a.instance_id, std::nullopt, now);
      if (!on) {
        co_return std::unexpected(std::move(on.error()));
      }
      if (!*on) {
        auto made = co_await open_date(&**connection, std::move(a), now);
        if (!made) {
          co_return std::unexpected(std::move(made.error()));
        }
        opened = std::move(*made);
      }
    }
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return opened;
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
  co_return co_await date_under_way(&**connection, instance_id, invitation, now);
}

asio::awaitable<std::expected<bool, Error>> date_on(Connection& connection, core::Uuid instance_id,
                                                    std::optional<core::Uuid> invitation,
                                                    core::Timestamp now) {
  return date_under_way(&connection, instance_id, invitation, now);
}

asio::awaitable<std::expected<std::optional<ActivityRecord>, Error>> get(Pool pool, core::Uuid id) {
  return fetch(std::move(pool), select("WHERE a.id = $1"), id, std::nullopt);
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

asio::awaitable<std::expected<
    std::vector<std::pair<ActivityRecord, std::optional<affinity::EventDeltas>>>, Error>>
by_message_ids(Pool pool, std::vector<core::Uuid> ids) {
  std::string sql = std::format(
      "SELECT {}, ev.effective_deltas, ev.effective_line_deltas, ev.label_changes FROM {} LEFT "
      "JOIN LATERAL ( SELECT x.effective_deltas, x.effective_line_deltas, x.label_changes FROM "
      "engine.companion_affinity c JOIN engine.companion_affinity_events x ON x.affinity_id = c.id "
      "WHERE a.settled_at IS NOT NULL AND c.session_id = a.session_id AND x.event_type = "
      "'activity' AND x.context->>'activity_id' = a.id::text LIMIT 1) ev ON true WHERE "
      "a.message_id = ANY($1) ORDER BY a.created_at, a.id",
      COLUMNS, FROM);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows = co_await query_as<ReceiptRow>(std::move(sql)).bind(ids).fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::vector<std::pair<ActivityRecord, std::optional<affinity::EventDeltas>>> out;
  out.reserve(rows->size());
  for (ReceiptRow& r : *rows) {
    out.emplace_back(std::move(r.activity),
                     affinity::EventDeltas::from_columns(r.effective_deltas,
                                                         r.effective_line_deltas, r.label_changes));
  }
  co_return out;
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

asio::awaitable<std::expected<bool, Error>> end_early(Pool pool, core::Uuid id,
                                                      core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto moved = co_await query(
                   "UPDATE engine.persona_events e SET ends_at = $2 FROM engine.activities a WHERE "
                   "a.id = $1 AND e.id = a.event_id AND e.started_at < $2 AND e.ends_at > $2")
                   .bind(id)
                   .bind(now)
                   .execute(**connection);
  if (!moved) {
    co_return std::unexpected(std::move(moved.error()));
  }
  co_return *moved > 0;
}

asio::awaitable<std::expected<SettleClaim, Error>>
claim_settlement(Pool pool, core::Uuid id, core::Timestamp now, core::Duration stale) {
  std::string sql = std::format(
      "WITH a AS ( UPDATE engine.activities SET settle_claimed_at = $2 WHERE id = $1 AND "
      "settled_at IS NULL AND (settle_claimed_at IS NULL OR settle_claimed_at < $3) RETURNING *) "
      "SELECT {} FROM a LEFT JOIN engine.persona_events e ON e.id = a.event_id",
      COLUMNS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto claimed = co_await query_as<ActivityRecord>(std::move(sql))
                     .bind(id)
                     .bind(now)
                     .bind(now - stale)
                     .fetch_optional(**connection);
  if (!claimed) {
    co_return std::unexpected(std::move(claimed.error()));
  }
  if (*claimed) {
    co_return SettleClaim{SettleClaim::Claimed{std::move(**claimed)}};
  }
  auto held =
      co_await query_as<ActivityRecord>(select("WHERE a.id = $1")).bind(id).fetch_one(**connection);
  if (!held) {
    co_return std::unexpected(std::move(held.error()));
  }
  if (held->settled_at) {
    co_return SettleClaim{SettleClaim::Settled{std::move(*held)}};
  }
  co_return SettleClaim{SettleClaim::Held{}};
}

asio::awaitable<std::expected<void, Error>> release_claim(Pool pool, core::Uuid id,
                                                          core::Timestamp claimed_at) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto released = co_await query("UPDATE engine.activities SET settle_claimed_at = NULL WHERE id = "
                                 "$1 AND settle_claimed_at = $2 AND settled_at IS NULL")
                      .bind(id)
                      .bind(claimed_at)
                      .execute(**connection);
  if (!released) {
    co_return std::unexpected(std::move(released.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<std::pair<std::vector<chat::ChatMessage>, std::int64_t>, Error>>
transcript(Pool pool, core::Uuid sub_session_id, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows =
      co_await query_as<chat::ChatMessage>("SELECT * FROM engine.chat_messages WHERE session_id = "
                                           "$1 ORDER BY sent_at DESC, id DESC LIMIT $2")
          .bind(sub_session_id)
          .bind(limit)
          .fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::ranges::reverse(*rows);
  if (rows->empty()) {
    co_return std::pair{std::move(*rows), std::int64_t{0}};
  }
  const chat::ChatMessage& oldest = rows->front();
  auto left_out =
      co_await query_scalar<std::int64_t>("SELECT count(*) FROM engine.chat_messages WHERE "
                                          "session_id = $1 AND (sent_at, id) < ($2, $3)")
          .bind(sub_session_id)
          .bind(oldest.sent_at)
          .bind(oldest.id)
          .fetch_one(**connection);
  if (!left_out) {
    co_return std::unexpected(std::move(left_out.error()));
  }
  co_return std::pair{std::move(*rows), *left_out};
}

asio::awaitable<std::expected<std::int64_t, Error>> substantive_turns(Pool pool,
                                                                      core::Uuid sub_session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<std::int64_t>(
      "SELECT count(*) FROM engine.chat_messages u WHERE u.session_id = $1 AND u.role = 'user' AND "
      "btrim(u.content) <> '' AND EXISTS (SELECT 1 FROM engine.chat_messages r WHERE "
      "r.user_message_id = u.id AND r.role = 'assistant' AND btrim(r.content) <> '')")
      .bind(sub_session_id)
      .fetch_one(**connection);
}

asio::awaitable<std::expected<void, Error>> mark_settled_in_tx(Connection& connection,
                                                               core::Uuid id, core::Timestamp now) {
  return mark_settled(&connection, id, now);
}

} // namespace eros::store::repo::activity
