// SPDX-License-Identifier: MIT
#include "eros/store/repo/events.hpp"

#include "eros/core/cycle.hpp"
#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tone.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/activity.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/life_choices.hpp"

#include <boost/asio/awaitable.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace eros::store::repo::events {

namespace {

namespace asio = boost::asio;

// An event row's columns: id, kind, session_id, started_at, ends_at, message_id.
using EventColumns = std::tuple<core::Uuid, std::string, std::optional<core::Uuid>, core::Timestamp,
                                core::Timestamp, std::optional<core::Uuid>>;

// The row as an event; none for a kind this build does not know.
std::optional<EventRecord> record(EventColumns columns) {
  auto& [id, kind, session_id, started_at, ends_at, message_id] = columns;
  const auto parsed = core::EventKind_parse(kind);
  if (!parsed) {
    return std::nullopt;
  }
  return EventRecord{
      .id = id,
      .kind = *parsed,
      .session_id = session_id,
      .started_at = started_at,
      .ends_at = ends_at,
      .message_id = message_id,
      .text = std::nullopt,
      .fkk = false,
  };
}

std::optional<EventRecord> record(std::optional<EventColumns> columns) {
  if (!columns) {
    return std::nullopt;
  }
  return record(std::move(*columns));
}

std::int32_t lookback_hours() {
  // chrono's `num_hours`: whole hours, truncated toward zero, as whole minutes over 60 are.
  return static_cast<std::int32_t>(core::lookback().num_minutes() / 60);
}

std::vector<std::string> wire_strings(const auto& kinds) {
  std::vector<std::string> out;
  out.reserve(std::size(kinds));
  for (const core::EventKind k : kinds) {
    out.emplace_back(core::as_str(k));
  }
  return out;
}

// `serde_json::from_value::<UserAction>(raw).ok()`.
std::optional<core::UserAction> parse_action(const core::Value& raw) {
  try {
    return core::Json(raw).get<core::UserAction>();
  } catch (const core::Json::exception&) {
    return std::nullopt;
  }
}

// Reads the action on the row `e.message_id` names into `e`, for a kind that points at the user:
// `fkk` for any such kind, `text` for a `custom_together` or a dance. The action counts only while
// it places this row's kind.
asio::awaitable<std::expected<void, Error>> read_action(Pool pool, EventRecord* e) {
  if (!e->message_id || !points_at_the_user(e->kind)) {
    co_return std::expected<void, Error>{};
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto raw = co_await action_of(std::move(pool), *e->message_id);
  if (!raw) {
    co_return std::unexpected(std::move(raw.error()));
  }
  if (!*raw) {
    co_return std::expected<void, Error>{};
  }
  core::Value& action_json = **raw;
  const bool fkk = core::stored_fkk(action_json);
  // The stored object also holds the decided `response`, which is not part of the action.
  const core::EventKind kind = e->kind;
  if (action_json.is_object()) {
    action_json.erase("response");
  }
  std::optional<core::UserAction> action = parse_action(action_json);
  if (action && core::together_kind(*action) != kind) {
    action.reset();
  }
  e->fkk = fkk && action.has_value();
  if (kind == core::EventKind::CustomTogether || kind == core::EventKind::DancingTogether ||
      kind == core::EventKind::NakedDancingTogether) {
    e->text = action ? core::together_text(*action) : std::nullopt;
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<void, Error>> lock(Connection* connection, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto locked = co_await query("SELECT pg_advisory_xact_lock(hashtextextended($1::text, 0))")
                    .bind(instance_id)
                    .execute(*connection);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<void, Error>>
end_foreground(Connection* connection, core::Uuid instance_id, core::Timestamp at) {
  std::vector<std::string> foreground = wire_strings(core::kinds_in(core::Slot::Foreground));
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto locked = co_await lock(connection, instance_id);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  // `started_at < $2`: a row starting at the moment itself is not capped, as its `ends_at` would
  // equal its `started_at`, which the table forbids.
  auto ended = co_await query("UPDATE engine.persona_events SET ends_at = $2 WHERE instance_id = "
                              "$1 AND started_at < $2 AND ends_at > $2 AND kind = ANY($3)")
                   .bind(instance_id)
                   .bind(at)
                   .bind(foreground)
                   .execute(*connection);
  if (!ended) {
    co_return std::unexpected(std::move(ended.error()));
  }
  co_return std::expected<void, Error>{};
}

// `insert_preempting_pointing_in_tx`: the preempting write with the row's `message_id`, the
// message the event is about.
asio::awaitable<std::expected<EventRecord, Error>>
insert_preempting_pointing(Connection* connection, NewEvent e,
                           std::optional<core::Uuid> message_id) {
  // The cap and the insert are two statements; the instance's lock, held to the caller's commit,
  // keeps any other writer from landing between them.
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto ended = co_await end_foreground(connection, e.instance_id, e.started_at);
  if (!ended) {
    co_return std::unexpected(std::move(ended.error()));
  }
  auto id = co_await query_scalar<core::Uuid>(
                "INSERT INTO engine.persona_events (instance_id, session_id, event_key, kind, "
                "started_at, ends_at, message_id) VALUES ($1, $2, $3, $4, $5, $6, $7) RETURNING id")
                .bind(e.instance_id)
                .bind(e.session_id)
                .bind(e.event_key)
                .bind(core::as_str(e.kind))
                .bind(e.started_at)
                .bind(e.ends_at)
                .bind(message_id)
                .fetch_one(*connection);
  if (!id) {
    co_return std::unexpected(std::move(id.error()));
  }
  co_return EventRecord{
      .id = *id,
      .kind = e.kind,
      .session_id = e.session_id,
      .started_at = e.started_at,
      .ends_at = e.ends_at,
      .message_id = message_id,
      .text = std::nullopt,
      .fkk = false,
  };
}

asio::awaitable<std::expected<void, Error>> place_together(Connection* connection, NewEvent e,
                                                           core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto locked = co_await lock(connection, e.instance_id);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  auto written = co_await query_scalar<bool>("SELECT EXISTS (SELECT 1 FROM engine.persona_events "
                                             "WHERE session_id = $1 AND event_key = $2)")
                     .bind(e.session_id)
                     .bind(e.event_key)
                     .fetch_one(*connection);
  if (!written) {
    co_return std::unexpected(std::move(written.error()));
  }
  if (*written) {
    co_return std::expected<void, Error>{};
  }
  auto on_a_date =
      co_await activity::date_on(*connection, e.instance_id, std::nullopt, e.started_at);
  if (!on_a_date) {
    co_return std::unexpected(std::move(on_a_date.error()));
  }
  if (*on_a_date) {
    co_return std::expected<void, Error>{};
  }
  const std::optional<core::Uuid> message_id =
      points_at_the_user(e.kind) ? std::optional(user_message_id) : std::nullopt;
  auto placed = co_await insert_preempting_pointing(connection, std::move(e), message_id);
  if (!placed) {
    co_return std::unexpected(std::move(placed.error()));
  }
  co_return std::expected<void, Error>{};
}

// `end_intimate`: the cause is `after`, else the `sent_at` of `message_id`; neither ends nothing.
asio::awaitable<std::expected<std::uint64_t, Error>>
end_intimate(Pool pool, core::Uuid instance_id, std::optional<core::Uuid> message_id,
             std::optional<core::Timestamp> after, core::Timestamp at) {
  std::vector<std::string> kinds = wire_strings(core::EventKind_ENDS_ON_CHEMISTRY_DROP);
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
  auto locked = co_await lock(&**connection, instance_id);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  // `started_at < $4`: a row starting at the moment itself is not capped, as its `ends_at` would
  // equal its `started_at`, which the table forbids.
  auto ended = co_await query(
                   "UPDATE engine.persona_events SET ends_at = $4 WHERE instance_id = $1 AND kind "
                   "= ANY($5) AND started_at < COALESCE($3, (SELECT m.sent_at FROM "
                   "engine.chat_messages m WHERE m.id = $2)) AND started_at < $4 AND ends_at > $4")
                   .bind(instance_id)
                   .bind(message_id)
                   .bind(after)
                   .bind(at)
                   .bind(kinds)
                   .execute(**connection);
  if (!ended) {
    co_return std::unexpected(std::move(ended.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return *ended;
}

} // namespace

core::PastEvent EventRecord::past() const {
  return core::PastEvent{.kind = kind, .started_at = started_at, .ends_at = ends_at};
}

CurrentEvents CurrentEvents::none(core::Timestamp at) {
  return CurrentEvents{
      .foreground = std::nullopt,
      .background = std::nullopt,
      .cycle = std::nullopt,
      .cycle_rows = core::CycleRows(),
      .at = at,
  };
}

asio::awaitable<std::expected<void, Error>> lock_instance(Connection& connection,
                                                          core::Uuid instance_id) {
  return lock(&connection, instance_id);
}

bool points_at_the_user(core::EventKind kind) { return core::together_group(kind).has_value(); }

asio::awaitable<std::expected<void, Error>>
end_foreground_in_tx(Connection& connection, core::Uuid instance_id, core::Timestamp at) {
  return end_foreground(&connection, instance_id, at);
}

asio::awaitable<std::expected<EventRecord, Error>> insert_preempting_in_tx(Connection& connection,
                                                                           NewEvent e) {
  return insert_preempting_pointing(&connection, std::move(e), std::nullopt);
}

asio::awaitable<std::expected<void, Error>> place_together_in_tx(Connection& connection, NewEvent e,
                                                                 core::Uuid user_message_id) {
  return place_together(&connection, std::move(e), user_message_id);
}

asio::awaitable<std::expected<std::optional<Inserted>, Error>>
insert(Pool pool, NewEvent e, std::optional<chat::ProactiveInsert> message) {
  std::vector<std::string> background = wire_strings(core::background_kinds());
  // The kinds whose row under way blocks a write. A row of a kind this build does not know blocks
  // none, nor does a `period_scare`, which occupies no foreground.
  std::vector<std::string> blocking;
  blocking.reserve(core::EventKind_ALL.size() + core::EventKind_SPECIAL.size());
  for (const core::EventKind k : core::EventKind_ALL) {
    if (k != core::EventKind::PeriodScare) {
      blocking.emplace_back(core::as_str(k));
    }
  }
  for (const core::EventKind k : core::EventKind_SPECIAL) {
    if (k != core::EventKind::PeriodScare) {
      blocking.emplace_back(core::as_str(k));
    }
  }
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
  auto locked = co_await lock(&**connection, e.instance_id);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  auto pending =
      co_await life_choices::pending_for_instance(**connection, e.instance_id, core::utc_now());
  if (!pending) {
    co_return std::unexpected(std::move(pending.error()));
  }
  if (*pending) {
    co_return std::optional<Inserted>{};
  }
  std::optional<chat::ChatMessage> written;
  if (message) {
    auto told =
        co_await query_as<chat::ChatMessage>(
            "INSERT INTO engine.chat_messages (id, session_id, role, content, generation_id, "
            "assistant_action_type, metadata, llm_attempts, gateway_errors, sent_at) VALUES ($1, "
            "$2, 'assistant', $3, $4, 'proactive', $5, $6, $7, $8) RETURNING *")
            .bind(message->id)
            .bind(e.session_id)
            .bind(message->content)
            .bind(message->generation_id)
            .bind(message->metadata)
            .bind(message->llm_attempts)
            .bind(message->gateway_errors)
            .bind(e.started_at)
            .fetch_one(**connection);
    if (!told) {
      co_return std::unexpected(std::move(told.error()));
    }
    written = std::move(*told);
  }
  const std::optional<core::Uuid> message_id = written ? std::optional(written->id) : std::nullopt;
  auto row =
      co_await query_as<EventColumns>(
          "INSERT INTO engine.persona_events (instance_id, session_id, event_key, kind, "
          "started_at, ends_at, message_id) SELECT $1, $2, $3, $4, $5, $6, $7 WHERE NOT EXISTS ( "
          "SELECT 1 FROM engine.persona_events p WHERE p.instance_id = $1 AND p.started_at > $5 - "
          "make_interval(hours => $8) AND p.ends_at > $5 AND p.kind = ANY($11) AND ($9 OR NOT "
          "(p.kind = ANY($10))) ) ON CONFLICT (session_id, event_key) DO NOTHING RETURNING id, "
          "kind, session_id, started_at, ends_at, message_id")
          .bind(e.instance_id)
          .bind(e.session_id)
          .bind(e.event_key)
          .bind(core::as_str(e.kind))
          .bind(e.started_at)
          .bind(e.ends_at)
          .bind(message_id)
          .bind(lookback_hours())
          .bind(core::is_background(e.kind))
          .bind(background)
          .bind(blocking)
          .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  std::optional<EventRecord> event = record(std::move(*row));
  if (!event) {
    co_return std::optional<Inserted>{};
  }
  if (written) {
    auto touched =
        co_await query("UPDATE engine.chat_sessions SET last_active_at = now() WHERE id = $1")
            .bind(e.session_id)
            .execute(**connection);
    if (!touched) {
      co_return std::unexpected(std::move(touched.error()));
    }
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return std::optional<Inserted>{
      Inserted{.event = std::move(*event), .message = std::move(written)}};
}

asio::awaitable<std::expected<EventRecord, Error>> insert_preempting(Pool pool, NewEvent e) {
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
  auto event = co_await insert_preempting_pointing(&**connection, std::move(e), std::nullopt);
  if (!event) {
    co_return std::unexpected(std::move(event.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return std::move(*event);
}

asio::awaitable<std::expected<std::uint64_t, Error>>
end_intimate_after_message(Pool pool, core::Uuid instance_id, core::Uuid message_id,
                           core::Timestamp at) {
  return end_intimate(std::move(pool), instance_id, message_id, std::nullopt, at);
}

asio::awaitable<std::expected<std::uint64_t, Error>>
end_intimate_after(Pool pool, core::Uuid instance_id, core::Timestamp after, core::Timestamp at) {
  return end_intimate(std::move(pool), instance_id, std::nullopt, after, at);
}

asio::awaitable<std::expected<std::optional<EventRecord>, Error>>
by_key(Pool pool, core::Uuid session_id, std::string event_key) {
  std::optional<EventRecord> e;
  {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    auto connection = co_await pool.acquire();
    if (!connection) {
      co_return std::unexpected(std::move(connection.error()));
    }
    auto row = co_await query_as<EventColumns>(
                   "SELECT id, kind, session_id, started_at, ends_at, message_id FROM "
                   "engine.persona_events WHERE session_id = $1 AND event_key = $2")
                   .bind(session_id)
                   .bind(event_key)
                   .fetch_optional(**connection);
    if (!row) {
      co_return std::unexpected(std::move(row.error()));
    }
    e = record(std::move(*row));
  }
  if (e) {
    auto read = co_await read_action(pool, &*e);
    if (!read) {
      co_return std::unexpected(std::move(read.error()));
    }
  }
  co_return e;
}

asio::awaitable<std::expected<std::optional<core::Value>, Error>> action_of(Pool pool,
                                                                            core::Uuid message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto action = co_await query_scalar<std::optional<core::Value>>(
                    "SELECT metadata->'action' FROM engine.chat_messages WHERE id = $1")
                    .bind(message_id)
                    .fetch_optional(**connection);
  if (!action) {
    co_return std::unexpected(std::move(action.error()));
  }
  if (!*action) {
    co_return std::optional<core::Value>{};
  }
  co_return std::move(**action);
}

asio::awaitable<std::expected<bool, Error>> ever(Pool pool, core::Uuid instance_id,
                                                 std::vector<core::EventKind> kinds) {
  std::vector<std::string> wire = wire_strings(kinds);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<bool>("SELECT EXISTS (SELECT 1 FROM engine.persona_events WHERE "
                                        "instance_id = $1 AND kind = ANY($2))")
      .bind(instance_id)
      .bind(wire)
      .fetch_one(**connection);
}

asio::awaitable<std::expected<bool, Error>>
ever_by(Pool pool, core::Uuid instance_id, std::vector<core::EventKind> kinds, core::Timestamp by) {
  std::vector<std::string> wire = wire_strings(kinds);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<bool>("SELECT EXISTS (SELECT 1 FROM engine.persona_events WHERE "
                                        "instance_id = $1 AND kind = ANY($2) AND started_at <= $3)")
      .bind(instance_id)
      .bind(wire)
      .bind(by)
      .fetch_one(**connection);
}

asio::awaitable<std::expected<std::vector<EventRecord>, Error>>
recent(Pool pool, core::Uuid instance_id, core::Timestamp since) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows = co_await query_as<EventColumns>(
                  "SELECT id, kind, session_id, started_at, ends_at, message_id FROM "
                  "engine.persona_events WHERE instance_id = $1 AND started_at >= $2 ORDER BY "
                  "started_at DESC, id DESC")
                  .bind(instance_id)
                  .bind(since)
                  .fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::vector<EventRecord> out;
  for (EventColumns& r : *rows) {
    if (auto e = record(std::move(r))) {
      out.push_back(std::move(*e));
    }
  }
  co_return out;
}

asio::awaitable<std::expected<CurrentEvents, Error>> current(Pool pool, core::Uuid instance_id,
                                                             std::optional<core::Uuid> at_message,
                                                             core::Timestamp now,
                                                             std::optional<core::Health> period) {
  // The moment, whether the row is a cycle row (rather than one under way), then the event's
  // columns.
  using Row = std::tuple<core::Timestamp, std::optional<bool>, std::optional<core::Uuid>,
                         std::optional<std::string>, std::optional<core::Uuid>,
                         std::optional<core::Timestamp>, std::optional<core::Timestamp>,
                         std::optional<core::Uuid>>;
  std::vector<Row> rows;
  {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    auto connection = co_await pool.acquire();
    if (!connection) {
      co_return std::unexpected(std::move(connection.error()));
    }
    auto read =
        co_await query_as<Row>(
            "WITH t AS (SELECT COALESCE( (SELECT a.sent_at FROM engine.chat_messages a WHERE a.id "
            "= $2), $3) AS at) SELECT t.at, p.cycle, p.id, p.kind, p.session_id, p.started_at, "
            "p.ends_at, p.message_id FROM t LEFT JOIN LATERAL ( SELECT false AS cycle, u.id, "
            "u.kind, u.session_id, u.started_at, u.ends_at, u.message_id FROM "
            "engine.persona_events u WHERE u.instance_id = $1 AND u.started_at <= t.at AND "
            "u.ends_at > t.at AND u.started_at > t.at - make_interval(hours => $4) UNION ALL "
            "(SELECT true, c.id, c.kind, c.session_id, c.started_at, c.ends_at, c.message_id FROM "
            "engine.persona_events c WHERE $5 AND c.instance_id = $1 AND c.kind = 'period' AND "
            "c.started_at <= t.at ORDER BY c.started_at DESC, c.id DESC LIMIT 1) UNION ALL "
            "(SELECT true, c.id, c.kind, c.session_id, c.started_at, c.ends_at, c.message_id FROM "
            "engine.persona_events c WHERE $5 AND c.instance_id = $1 AND c.kind = 'period_scare' "
            "AND c.started_at <= t.at ORDER BY c.started_at DESC, c.id DESC LIMIT 1) ) p ON true "
            "ORDER BY p.started_at DESC, p.id DESC")
            .bind(instance_id)
            .bind(at_message)
            .bind(now)
            .bind(lookback_hours())
            .bind(period.has_value())
            .fetch_all(**connection);
    if (!read) {
      co_return std::unexpected(std::move(read.error()));
    }
    rows = std::move(*read);
  }
  CurrentEvents out = CurrentEvents::none(rows.empty() ? now : std::get<0>(rows.front()));
  std::optional<EventRecord> anchor;
  std::optional<EventRecord> scare;
  for (Row& r : rows) {
    auto& [moment, cycle_row, id, kind, session_id, started_at, ends_at, message_id] = r;
    if (!id || !kind || !started_at || !ends_at) {
      continue;
    }
    auto e =
        record(EventColumns{*id, std::move(*kind), session_id, *started_at, *ends_at, message_id});
    if (!e) {
      continue;
    }
    if (cycle_row == std::optional<bool>(true)) {
      if (e->kind == core::EventKind::Period) {
        anchor = std::move(e);
      } else if (e->kind == core::EventKind::PeriodScare) {
        scare = std::move(e);
      }
      continue;
    }
    std::optional<EventRecord>* slot = nullptr;
    switch (core::slot(e->kind)) {
    case core::Slot::Foreground:
      slot = &out.foreground;
      break;
    case core::Slot::Background:
      slot = &out.background;
      break;
    case core::Slot::Cycle:
      continue;
    }
    if (!slot->has_value()) {
      *slot = std::move(e);
    }
  }
  if (out.foreground) {
    auto read = co_await read_action(pool, &*out.foreground);
    if (!read) {
      co_return std::unexpected(std::move(read.error()));
    }
  }
  if (period) {
    out.cycle_rows = core::CycleRows{
        .period = anchor ? std::optional(anchor->past()) : std::nullopt,
        .scare = scare ? std::optional(scare->past()) : std::nullopt,
    };
    if (const auto s = core::state(out.cycle_rows, *period, out.at)) {
      // The row's message when the state is the anchor or the scare.
      std::optional<core::Uuid> message_id;
      const std::array<const std::optional<EventRecord>*, 2> rows_read{&anchor, &scare};
      for (const std::optional<EventRecord>* r : rows_read) {
        if (*r && (*r)->kind == s->kind && (*r)->started_at == s->started_at) {
          message_id = (*r)->message_id;
          break;
        }
      }
      out.cycle = CycleEvent{
          .kind = s->kind,
          .started_at = s->started_at,
          .ends_at = s->ends_at,
          .message_id = message_id,
      };
    }
  }
  co_return out;
}

asio::awaitable<std::expected<std::map<core::Uuid, EventRecord>, Error>>
backgrounds_at(Pool pool, std::vector<core::Uuid> instance_ids, core::Timestamp at) {
  // The instance, then the event's columns.
  using Row = std::tuple<core::Uuid, core::Uuid, std::string, std::optional<core::Uuid>,
                         core::Timestamp, core::Timestamp, std::optional<core::Uuid>>;
  std::vector<std::string> background = wire_strings(core::kinds_in(core::Slot::Background));
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows = co_await query_as<Row>(
                  "SELECT DISTINCT ON (instance_id) instance_id, id, kind, session_id, started_at, "
                  "ends_at, message_id FROM engine.persona_events WHERE instance_id = ANY($1) AND "
                  "kind = ANY($2) AND started_at <= $3 AND ends_at > $3 AND started_at > $3 - "
                  "make_interval(hours => $4) ORDER BY instance_id, started_at DESC, id DESC")
                  .bind(instance_ids)
                  .bind(background)
                  .bind(at)
                  .bind(lookback_hours())
                  .fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::map<core::Uuid, EventRecord> out;
  for (Row& r : *rows) {
    auto& [instance_id, id, kind, session_id, started_at, ends_at, message_id] = r;
    if (auto e = record(
            EventColumns{id, std::move(kind), session_id, started_at, ends_at, message_id})) {
      out.insert_or_assign(instance_id, std::move(*e));
    }
  }
  co_return out;
}

asio::awaitable<std::expected<std::optional<EventRecord>, Error>>
unexplained_offline(Pool pool, core::Uuid session_id, core::Uuid instance_id, core::Timestamp at,
                    std::vector<core::EventKind> offline) {
  std::vector<std::string> kinds = wire_strings(offline);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row =
      co_await query_as<EventColumns>(
          "WITH off AS ( SELECT id, kind, session_id, started_at, ends_at, message_id FROM "
          "engine.persona_events WHERE instance_id = $2 AND kind = ANY($4) AND ends_at <= $3 AND "
          "started_at > $3 - make_interval(hours => $5) ORDER BY started_at DESC, id DESC LIMIT 1 "
          ") SELECT off.id, off.kind, off.session_id, off.started_at, off.ends_at, "
          "off.message_id FROM off WHERE EXISTS (SELECT 1 FROM engine.chat_messages m WHERE "
          "m.session_id = $1 AND m.role = 'user' AND m.ghost_decision AND m.sent_at >= "
          "off.started_at AND m.sent_at < off.ends_at) AND NOT EXISTS (SELECT 1 FROM "
          "engine.chat_messages m WHERE m.session_id = $1 AND m.role = 'assistant' AND m.content "
          "<> '' AND m.sent_at > off.ends_at AND m.sent_at <= $3)")
          .bind(session_id)
          .bind(instance_id)
          .bind(at)
          .bind(kinds)
          .bind(lookback_hours())
          .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  co_return record(std::move(*row));
}

asio::awaitable<std::expected<bool, Error>> just_woke(Pool pool, core::Uuid session_id,
                                                      core::Uuid instance_id, core::Timestamp at) {
  std::vector<std::string> kinds = wire_strings(core::EventKind_WAKES_FROM);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<bool>(
      "WITH woke AS ( SELECT ends_at FROM engine.persona_events WHERE instance_id = $2 AND "
      "session_id = $1 AND kind = ANY($4) AND started_at <= $3 ORDER BY started_at DESC, id DESC "
      "LIMIT 1 ) SELECT EXISTS ( SELECT 1 FROM woke WHERE woke.ends_at <= $3 AND woke.ends_at >= "
      "$3 - make_interval(hours => $5) AND NOT EXISTS (SELECT 1 FROM engine.chat_messages m WHERE "
      "m.session_id = $1 AND m.role = 'assistant' AND btrim(m.content) <> '' AND m.sent_at > "
      "woke.ends_at AND m.sent_at <= $3))")
      .bind(session_id)
      .bind(instance_id)
      .bind(at)
      .bind(kinds)
      .bind(static_cast<std::int32_t>(core::WOKE_WITHIN_HOURS))
      .fetch_one(**connection);
}

asio::awaitable<std::expected<std::optional<std::pair<EventRecord, bool>>, Error>>
unreturned_separation(Pool pool, core::Uuid session_id, core::Uuid instance_id,
                      core::Timestamp at) {
  using Row = std::tuple<core::Uuid, std::string, std::optional<core::Uuid>, core::Timestamp,
                         core::Timestamp, std::optional<core::Uuid>, bool>;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row = co_await query_as<Row>(
                 "WITH sep AS ( SELECT e.id, e.kind, e.session_id, e.started_at, e.ends_at, "
                 "e.message_id FROM engine.life_choices c JOIN engine.persona_events e ON e.id = "
                 "c.event_id WHERE c.session_id = $1 AND c.status = 'accepted' AND e.instance_id "
                 "= $2 AND e.kind = $4 AND e.ends_at <= $3 AND e.started_at > $3 - "
                 "make_interval(hours => $5) ORDER BY e.started_at DESC, e.id DESC LIMIT 1 ) "
                 "SELECT sep.id, sep.kind, sep.session_id, sep.started_at, sep.ends_at, "
                 "sep.message_id, EXISTS (SELECT 1 FROM engine.chat_messages m WHERE "
                 "m.session_id = $1 AND m.role = 'user' AND m.ghost_decision AND m.sent_at >= "
                 "sep.started_at AND m.sent_at < sep.ends_at) FROM sep WHERE NOT EXISTS (SELECT "
                 "1 FROM engine.chat_messages m WHERE m.session_id = $1 AND m.role = 'assistant' "
                 "AND m.content <> '' AND m.sent_at > sep.ends_at AND m.sent_at <= $3)")
                 .bind(session_id)
                 .bind(instance_id)
                 .bind(at)
                 .bind(core::as_str(core::EventKind::TakingSpace))
                 .bind(lookback_hours())
                 .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return std::optional<std::pair<EventRecord, bool>>{};
  }
  auto& [id, kind, sid, started_at, ends_at, message_id, wrote] = **row;
  auto e = record(EventColumns{id, std::move(kind), sid, started_at, ends_at, message_id});
  if (!e) {
    co_return std::optional<std::pair<EventRecord, bool>>{};
  }
  co_return std::optional<std::pair<EventRecord, bool>>{std::pair{std::move(*e), wrote}};
}

asio::awaitable<std::expected<std::optional<EventRecord>, Error>>
unresolved_scare(Pool pool, core::Uuid session_id, core::Uuid instance_id, core::Timestamp at) {
  std::vector<std::string> scares;
  for (const core::EventKind k : core::EventKind_ALL) {
    if (core::is_false_alarm(k)) {
      scares.emplace_back(core::as_str(k));
    }
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row =
      co_await query_as<EventColumns>(
          "WITH scare AS ( SELECT id, kind, session_id, started_at, ends_at, message_id FROM "
          "engine.persona_events WHERE instance_id = $2 AND session_id = $1 AND kind = ANY($4) "
          "AND ends_at <= $3 AND started_at > $3 - make_interval(hours => $5) ORDER BY ends_at "
          "DESC, id DESC LIMIT 1 ) SELECT scare.id, scare.kind, scare.session_id, "
          "scare.started_at, scare.ends_at, scare.message_id FROM scare WHERE NOT EXISTS (SELECT "
          "1 FROM engine.chat_messages m WHERE m.session_id = $1 AND m.role = 'assistant' AND "
          "m.content <> '' AND m.sent_at > scare.ends_at AND m.sent_at <= $3)")
          .bind(session_id)
          .bind(instance_id)
          .bind(at)
          .bind(scares)
          .bind(lookback_hours())
          .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  co_return record(std::move(*row));
}

} // namespace eros::store::repo::events
