// SPDX-License-Identifier: MIT
#include "eros/store/repo/events.hpp"

#include "eros/core/cycle.hpp"
#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <array>
#include <cstdint>
#include <expected>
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

// Whether a row of `kind` that a user's action places points at the user's message that asked.
bool points_at_the_user(core::EventKind kind) { return core::together_group(kind).has_value(); }

// The `metadata.action` of the message `message_id`, if it has one.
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

asio::awaitable<std::expected<std::uint64_t, Error>>
end_intimate_after_message(Pool pool, core::Uuid instance_id, core::Uuid message_id,
                           core::Timestamp at) {
  // Upstream's `end_intimate` with the cause `message_id` and no `after`.
  const std::optional<core::Uuid> cause_message = message_id;
  const std::optional<core::Timestamp> after;
  std::vector<std::string> kinds = wire_strings(core::EventKind_ENDS_ON_CHEMISTRY_DROP);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An error past `begin` returns the connection inside the transaction: the pool closes it and
  // the server rolls the transaction back.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  // `lock_instance`: the instance's transaction-scoped advisory lock.
  auto locked = co_await query("SELECT pg_advisory_xact_lock(hashtextextended($1::text, 0))")
                    .bind(instance_id)
                    .execute(**connection);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  auto ended = co_await query("UPDATE engine.persona_events SET ends_at = $4 WHERE instance_id = "
                              "$1 AND kind = ANY($5) AND started_at < COALESCE($3, (SELECT "
                              "m.sent_at FROM engine.chat_messages m WHERE m.id = $2)) AND "
                              "started_at < $4 AND ends_at > $4")
                   .bind(instance_id)
                   .bind(cause_message)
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
