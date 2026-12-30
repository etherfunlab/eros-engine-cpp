// SPDX-License-Identifier: MIT
#include "eros/store/repo/life_choices.hpp"

#include "eros/core/relationship.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/events.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::life_choices {

namespace {

namespace asio = boost::asio;

// How long a choice waits for an answer; a choice never stores its expiry.
constexpr std::int32_t PENDING_HOURS = 24;

// A choice's columns, in `LifeChoiceRecord` order.
constexpr std::string_view COLUMNS =
    "id, session_id, kind, status, tier_gap, asked_at, resolved_at, message_id, event_id";

constexpr auto WIRE = std::to_array<std::pair<LifeChoiceKind, std::string_view>>({
    {LifeChoiceKind::AskForSpace, "ask_for_space"},
    {LifeChoiceKind::SleepTogether, "sleep_together"},
    {LifeChoiceKind::FallAsleepTogether, "fall_asleep_together"},
    {LifeChoiceKind::Propose, "propose"},
    {LifeChoiceKind::Confess, "confess"},
    {LifeChoiceKind::PartnerUp, "partner_up"},
    {LifeChoiceKind::BreakUp, "break_up"},
    {LifeChoiceKind::TravelTogether, "travel_together"},
    {LifeChoiceKind::BatheTogether, "bathe_together"},
    {LifeChoiceKind::EatTogether, "eat_together"},
    {LifeChoiceKind::FormalDinner, "formal_dinner"},
    {LifeChoiceKind::BailOut, "bail_out"},
});

asio::awaitable<std::expected<std::optional<LifeChoiceRecord>, Error>>
resolve_on(Connection* connection, core::Uuid choice_id, std::string status, core::Timestamp now) {
  std::string sql = std::format("UPDATE engine.life_choices SET status = $2, resolved_at = $3 "
                                "WHERE id = $1 AND status = 'pending' AND asked_at > $3 - "
                                "make_interval(hours => $4) RETURNING {}",
                                COLUMNS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await query_as<LifeChoiceRecord>(std::move(sql))
      .bind(choice_id)
      .bind(status)
      .bind(now)
      .bind(PENDING_HOURS)
      .fetch_optional(*connection);
}

asio::awaitable<std::expected<void, Error>>
set_event_on(Connection* connection, core::Uuid choice_id, core::Uuid event_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto set = co_await query("UPDATE engine.life_choices SET event_id = $2 WHERE id = $1")
                 .bind(choice_id)
                 .bind(event_id)
                 .execute(*connection);
  if (!set) {
    co_return std::unexpected(std::move(set.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<bool, Error>>
pending_on(Connection* connection, core::Uuid instance_id, core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await query_scalar<bool>(
      "SELECT EXISTS (SELECT 1 FROM engine.life_choices c JOIN engine.chat_sessions s ON s.id = "
      "c.session_id WHERE s.instance_id = $1 AND c.status = 'pending' AND c.asked_at > $2 - "
      "make_interval(hours => $3))")
      .bind(instance_id)
      .bind(now)
      .bind(PENDING_HOURS)
      .fetch_one(*connection);
}

asio::awaitable<std::expected<std::optional<core::Timestamp>, Error>>
streak_anchor_on(Connection* connection, core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await query_scalar<std::optional<core::Timestamp>>(
      "SELECT GREATEST( (SELECT GREATEST(c.asked_at, c.resolved_at, e.ends_at) FROM "
      "engine.life_choices c LEFT JOIN engine.persona_events e ON e.id = c.event_id AND c.kind = "
      "'ask_for_space' WHERE c.session_id = $1 ORDER BY c.asked_at DESC LIMIT 1), (SELECT "
      "max(r.created_at) FROM engine.companion_affinity_events r JOIN engine.companion_affinity "
      "a ON a.id = r.affinity_id WHERE a.session_id = $1 AND r.event_type = 'relationship'))")
      .bind(session_id)
      .fetch_one(*connection);
}

} // namespace

std::string_view as_str(LifeChoiceKind self) {
  return std::ranges::find(WIRE, self, &std::pair<LifeChoiceKind, std::string_view>::first)->second;
}

std::optional<LifeChoiceKind> LifeChoiceKind_parse(std::string_view s) {
  const auto* entry =
      std::ranges::find(WIRE, s, &std::pair<LifeChoiceKind, std::string_view>::second);
  if (entry == WIRE.end()) {
    return std::nullopt;
  }
  return entry->first;
}

std::optional<std::string_view> user_ask(LifeChoiceKind self) {
  switch (self) {
  case LifeChoiceKind::SleepTogether:
    return "sex_together";
  case LifeChoiceKind::FallAsleepTogether:
    return "fall_asleep_together";
  case LifeChoiceKind::Propose:
    return "propose";
  default:
    return std::nullopt;
  }
}

std::optional<core::StatusAsk> status_ask(LifeChoiceKind self) {
  switch (self) {
  case LifeChoiceKind::Confess:
    return core::StatusAsk::Confess;
  case LifeChoiceKind::PartnerUp:
    return core::StatusAsk::PartnerUp;
  case LifeChoiceKind::Propose:
    return core::StatusAsk::Propose;
  case LifeChoiceKind::BreakUp:
    return core::StatusAsk::BreakUp;
  default:
    return std::nullopt;
  }
}

bool is_romantic(LifeChoiceKind self) {
  switch (self) {
  case LifeChoiceKind::SleepTogether:
  case LifeChoiceKind::FallAsleepTogether:
  case LifeChoiceKind::Propose:
  case LifeChoiceKind::Confess:
  case LifeChoiceKind::BatheTogether:
  case LifeChoiceKind::FormalDinner:
    return true;
  default:
    return false;
  }
}

core::Timestamp LifeChoiceRecord::expires_at() const {
  return asked_at + core::Duration::hours(PENDING_HOURS);
}

bool LifeChoiceRecord::is_pending(core::Timestamp now) const {
  return status == "pending" && now < expires_at();
}

std::string_view LifeChoiceRecord::status_at(core::Timestamp now) const& {
  if (status == "pending" && now >= expires_at()) {
    return "expired";
  }
  return status;
}

std::expected<LifeChoiceRecord, Error> from_row(const Row& row,
                                                std::type_identity<LifeChoiceRecord> /*type*/) {
  RowReader r{row};
  return r.finish(LifeChoiceRecord{
      .id = r.get<core::Uuid>("id"),
      .session_id = r.get<core::Uuid>("session_id"),
      .kind = r.get<std::string>("kind"),
      .status = r.get<std::string>("status"),
      .tier_gap = r.get<std::optional<std::int16_t>>("tier_gap"),
      .asked_at = r.get<core::Timestamp>("asked_at"),
      .resolved_at = r.get<std::optional<core::Timestamp>>("resolved_at"),
      .message_id = r.get<std::optional<core::Uuid>>("message_id"),
      .event_id = r.get<std::optional<core::Uuid>>("event_id"),
  });
}

asio::awaitable<std::expected<std::optional<LifeChoiceRecord>, Error>>
insert_ask(Pool pool, core::Uuid session_id, LifeChoiceKind kind,
           std::optional<std::int16_t> tier_gap, std::optional<core::Timestamp> anchor_seen,
           chat::ProactiveInsert message) {
  std::string sql = std::format("INSERT INTO engine.life_choices (session_id, kind, tier_gap, "
                                "asked_at, message_id) VALUES ($1, $2, $3, $4, $5) RETURNING {}",
                                COLUMNS);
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
  // The lock's key is the session's instance, a column that never changes, so reading it ahead of
  // the lock is safe.
  auto instance_id =
      co_await query_scalar<core::Uuid>(
          "SELECT instance_id FROM engine.chat_sessions WHERE id = $1 AND instance_id IS NOT NULL")
          .bind(session_id)
          .fetch_one(**connection);
  if (!instance_id) {
    co_return std::unexpected(std::move(instance_id.error()));
  }
  auto locked = co_await events::lock_instance(**connection, *instance_id);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  auto touched =
      co_await query("UPDATE engine.chat_sessions SET last_active_at = now() WHERE id = $1")
          .bind(session_id)
          .execute(**connection);
  if (!touched) {
    co_return std::unexpected(std::move(touched.error()));
  }
  auto pending = co_await pending_on(&**connection, *instance_id, core::utc_now());
  if (!pending) {
    co_return std::unexpected(std::move(pending.error()));
  }
  if (*pending) {
    co_return std::optional<LifeChoiceRecord>{};
  }
  auto anchor = co_await streak_anchor_on(&**connection, session_id);
  if (!anchor) {
    co_return std::unexpected(std::move(anchor.error()));
  }
  if (*anchor != anchor_seen) {
    co_return std::optional<LifeChoiceRecord>{};
  }
  auto sent_at =
      co_await query_scalar<core::Timestamp>(
          "INSERT INTO engine.chat_messages (id, session_id, role, content, generation_id, "
          "assistant_action_type, metadata, llm_attempts, gateway_errors) VALUES ($1, $2, "
          "'assistant', $3, $4, 'proactive', $5, $6, $7) RETURNING sent_at")
          .bind(message.id)
          .bind(session_id)
          .bind(message.content)
          .bind(message.generation_id)
          .bind(message.metadata)
          .bind(message.llm_attempts)
          .bind(message.gateway_errors)
          .fetch_one(**connection);
  if (!sent_at) {
    co_return std::unexpected(std::move(sent_at.error()));
  }
  auto choice = co_await query_as<LifeChoiceRecord>(std::move(sql))
                    .bind(session_id)
                    .bind(as_str(kind))
                    .bind(tier_gap)
                    .bind(*sent_at)
                    .bind(message.id)
                    .fetch_one(**connection);
  if (!choice) {
    co_return std::unexpected(std::move(choice.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return std::optional<LifeChoiceRecord>{std::move(*choice)};
}

asio::awaitable<std::expected<std::vector<LifeChoiceRecord>, Error>>
by_message_ids(Pool pool, std::vector<core::Uuid> message_ids) {
  if (message_ids.empty()) {
    co_return std::vector<LifeChoiceRecord>{};
  }
  std::string sql =
      std::format("SELECT {} FROM engine.life_choices WHERE message_id = ANY($1)", COLUMNS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<LifeChoiceRecord>(std::move(sql))
      .bind(message_ids)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::optional<LifeChoiceRecord>, Error>> get(Pool pool,
                                                                           core::Uuid choice_id) {
  std::string sql = std::format("SELECT {} FROM engine.life_choices WHERE id = $1", COLUMNS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<LifeChoiceRecord>(std::move(sql))
      .bind(choice_id)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<std::optional<LifeChoiceRecord>, Error>>
pending(Pool pool, core::Uuid session_id, core::Timestamp now) {
  std::string sql = std::format("SELECT {} FROM engine.life_choices WHERE session_id = $1 AND "
                                "status = 'pending' AND asked_at > $2 - make_interval(hours => "
                                "$3) ORDER BY asked_at DESC LIMIT 1",
                                COLUMNS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<LifeChoiceRecord>(std::move(sql))
      .bind(session_id)
      .bind(now)
      .bind(PENDING_HOURS)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<bool, Error>> pending_for_instance(Pool pool, core::Uuid instance_id,
                                                                 core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await pending_on(&**connection, instance_id, now);
}

asio::awaitable<std::expected<bool, Error>>
pending_for_instance(Connection& connection, core::Uuid instance_id, core::Timestamp now) {
  return pending_on(&connection, instance_id, now);
}

asio::awaitable<std::expected<std::optional<LifeChoiceRecord>, Error>>
resolve(Pool pool, core::Uuid choice_id, std::string status, core::Timestamp now) {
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
  auto resolved = co_await resolve_on(&**connection, choice_id, std::move(status), now);
  if (!resolved) {
    co_return std::unexpected(std::move(resolved.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return std::move(*resolved);
}

asio::awaitable<std::expected<std::optional<LifeChoiceRecord>, Error>>
resolve_in_tx(Connection& connection, core::Uuid choice_id, std::string status,
              core::Timestamp now) {
  return resolve_on(&connection, choice_id, std::move(status), now);
}

asio::awaitable<std::expected<std::optional<core::Timestamp>, Error>>
streak_anchor(Pool pool, core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await streak_anchor_on(&**connection, session_id);
}

asio::awaitable<std::expected<bool, Error>> settled(Pool pool, core::Uuid session_id,
                                                    LifeChoiceKind kind) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  std::optional<std::string> asked_back;
  if (const auto wire = user_ask(kind)) {
    asked_back = std::string(*wire);
  }
  co_return co_await query_scalar<bool>(
      "SELECT EXISTS (SELECT 1 FROM engine.life_choices WHERE session_id = $1 AND kind = $2 AND "
      "status IN ('accepted', 'ignored')) OR EXISTS (SELECT 1 FROM engine.chat_messages m WHERE "
      "m.session_id IN (SELECT $1::uuid UNION ALL SELECT d.sub_session_id FROM engine.activities "
      "d WHERE d.session_id = $1) AND m.role = 'user' AND m.metadata -> 'action' ->> 'type' = $3 "
      "AND m.metadata -> 'action' ->> 'response' = 'accept')")
      .bind(session_id)
      .bind(as_str(kind))
      .bind(asked_back)
      .fetch_one(**connection);
}

asio::awaitable<std::expected<bool, Error>>
settled_since(Pool pool, core::Uuid session_id, LifeChoiceKind kind, core::Timestamp since) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<bool>(
      "SELECT EXISTS (SELECT 1 FROM engine.life_choices WHERE session_id = $1 AND kind "
      "= $2 AND status IN ('accepted', 'ignored') AND resolved_at > $3)")
      .bind(session_id)
      .bind(as_str(kind))
      .bind(since)
      .fetch_one(**connection);
}

asio::awaitable<std::expected<bool, Error>>
asked_since(Pool pool, core::Uuid instance_id, LifeChoiceKind kind, core::Timestamp since) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<bool>(
      "SELECT EXISTS (SELECT 1 FROM engine.life_choices c JOIN engine.chat_sessions s "
      "ON s.id = c.session_id WHERE s.instance_id = $1 AND c.kind = $2 AND c.asked_at "
      ">= $3)")
      .bind(instance_id)
      .bind(as_str(kind))
      .bind(since)
      .fetch_one(**connection);
}

asio::awaitable<std::expected<bool, Error>>
answered_since(Pool pool, core::Uuid session_id, LifeChoiceKind kind, core::Timestamp since) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<bool>(
      "SELECT EXISTS (SELECT 1 FROM engine.life_choices WHERE session_id = $1 AND kind "
      "= $2 AND status IN ('accepted', 'declined', 'ignored') AND resolved_at > $3)")
      .bind(session_id)
      .bind(as_str(kind))
      .bind(since)
      .fetch_one(**connection);
}

asio::awaitable<std::expected<void, Error>> set_event(Pool pool, core::Uuid choice_id,
                                                      core::Uuid event_id) {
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
  auto set = co_await set_event_on(&**connection, choice_id, event_id);
  if (!set) {
    co_return std::unexpected(std::move(set.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<void, Error>>
set_event_in_tx(Connection& connection, core::Uuid choice_id, core::Uuid event_id) {
  return set_event_on(&connection, choice_id, event_id);
}

} // namespace eros::store::repo::life_choices
