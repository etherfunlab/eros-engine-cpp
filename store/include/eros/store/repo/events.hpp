// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `EventRepo` (`events.rs`): life events, one row each in `engine.persona_events`. A
// row of a kind this build does not know reads as no event.

#include "eros/core/cycle.hpp"
#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace eros::store::repo::events {

// `EventRecord`. `session_id` is where the event was drawn and told, `message_id` the message that
// told it, or for a together kind the user's message that asked; `text` and `fkk` are read from
// that message's action by `current` and `by_key` only.
struct EventRecord {
  core::Uuid id;
  core::EventKind kind{};
  std::optional<core::Uuid> session_id;
  core::Timestamp started_at;
  core::Timestamp ends_at;
  std::optional<core::Uuid> message_id;
  std::optional<std::string> text;
  bool fkk = false;

  [[nodiscard]] core::PastEvent past() const;

  bool operator==(const EventRecord&) const = default;
};

// `CycleEvent`: her period or a late-period scare under way.
struct CycleEvent {
  core::EventKind kind{};
  core::Timestamp started_at;
  core::Timestamp ends_at;
  std::optional<core::Uuid> message_id;

  bool operator==(const CycleEvent&) const = default;
};

// `CurrentEvents`: the events under way at a moment, one per slot, and that moment.
struct CurrentEvents {
  std::optional<EventRecord> foreground;
  std::optional<EventRecord> background;
  std::optional<CycleEvent> cycle;
  // The rows `cycle` was derived from.
  core::CycleRows cycle_rows;
  core::Timestamp at;

  // Nothing under way at `at`.
  static CurrentEvents none(core::Timestamp at);

  bool operator==(const CurrentEvents&) const = default;
};

// `NewEvent`: an event to write.
struct NewEvent {
  core::Uuid instance_id;
  core::Uuid session_id;
  std::string event_key;
  core::EventKind kind{};
  core::Timestamp started_at;
  core::Timestamp ends_at;
};

// `Inserted`: what `insert` wrote; no `message` for an event placed without one.
struct Inserted {
  EventRecord event;
  std::optional<chat::ChatMessage> message;
};

// `lock_instance`: the instance's transaction-scoped advisory lock, which serialises the writers
// of its incidents and asks. Every writer takes it as its first statement, before a session or an
// affinity row's lock. The connection must outlive the returned operation.
boost::asio::awaitable<std::expected<void, Error>> lock_instance(Connection& connection,
                                                                 core::Uuid instance_id);

// `points_at_the_user`: whether a row of `kind` that a user's action places points at the user's
// message that asked, not at hers: every together kind does.
bool points_at_the_user(core::EventKind kind);

// The three below run inside the caller's transaction, which they neither begin nor commit; the
// connection must outlive the returned operation. After an error the transaction is unusable.

// `end_foreground_in_tx`: end every foreground of the instance under way at `at` there, under the
// instance's lock; a background or a cycle row keeps running.
boost::asio::awaitable<std::expected<void, Error>>
end_foreground_in_tx(Connection& connection, core::Uuid instance_id, core::Timestamp at);

// `insert_preempting_in_tx`: write an event that displaces what she is doing: every foreground
// under way at its start ends there and the event lands whether or not one was. A repeated
// `event_key` in the session is an error.
boost::asio::awaitable<std::expected<EventRecord, Error>>
insert_preempting_in_tx(Connection& connection, NewEvent e);

// `place_together_in_tx`: `insert_preempting_in_tx` for the event an accepted together action puts
// her in, unless `event_key` is already written in the session or a date of the instance has not
// ended at the start. The row of a kind that points at the user points at `user_message_id`.
boost::asio::awaitable<std::expected<void, Error>>
place_together_in_tx(Connection& connection, NewEvent e, core::Uuid user_message_id);

// `insert`: the event and, when it has one, the message that tells it, sent at the event's start,
// in one transaction. None, with nothing written, while a foreground is under way at the start (for
// a background, any event; a `period_scare` counts as neither), while a session of the instance
// waits for an answer to an ask, or on a repeated `event_key` in the session.
boost::asio::awaitable<std::expected<std::optional<Inserted>, Error>>
insert(Pool pool, NewEvent e, std::optional<chat::ProactiveInsert> message);

// `insert_preempting`: `insert_preempting_in_tx` in its own transaction.
boost::asio::awaitable<std::expected<EventRecord, Error>> insert_preempting(Pool pool, NewEvent e);

// `end_intimate_after_message`: every event of the instance of a kind in
// `EventKind_ENDS_ON_CHEMISTRY_DROP` that started before `message_id` was sent and is under way at
// `at` ends at `at`, in its own transaction under the instance's lock; the rows ended.
boost::asio::awaitable<std::expected<std::uint64_t, Error>>
end_intimate_after_message(Pool pool, core::Uuid instance_id, core::Uuid message_id,
                           core::Timestamp at);

// `end_intimate_after`: `end_intimate_after_message` for a drop caused at `after` rather than by a
// message: what started before `after` ends.
boost::asio::awaitable<std::expected<std::uint64_t, Error>>
end_intimate_after(Pool pool, core::Uuid instance_id, core::Timestamp after, core::Timestamp at);

// `by_key`: the event written in the session under `event_key`, with its text and `fkk`.
boost::asio::awaitable<std::expected<std::optional<EventRecord>, Error>>
by_key(Pool pool, core::Uuid session_id, std::string event_key);

// `action_of`: the `metadata.action` of the message `message_id`, if it has one.
boost::asio::awaitable<std::expected<std::optional<core::Value>, Error>>
action_of(Pool pool, core::Uuid message_id);

// `ever`: whether the instance has ever had an event of any of `kinds`, however long ago.
boost::asio::awaitable<std::expected<bool, Error>> ever(Pool pool, core::Uuid instance_id,
                                                        std::vector<core::EventKind> kinds);

// `ever_by`: `ever` over the rows started by `by`, the moment itself included.
boost::asio::awaitable<std::expected<bool, Error>>
ever_by(Pool pool, core::Uuid instance_id, std::vector<core::EventKind> kinds, core::Timestamp by);

// `recent`: the instance's events started at or after `since`, newest first.
boost::asio::awaitable<std::expected<std::vector<EventRecord>, Error>>
recent(Pool pool, core::Uuid instance_id, core::Timestamp since);

// `current`: the events under way at `at_message`'s `sent_at`, or at `now` without one, and for a
// persona with a period (`period`) the cycle state there. A foreground that points at a user's
// message gets its action's text and `fkk`.
boost::asio::awaitable<std::expected<CurrentEvents, Error>>
current(Pool pool, core::Uuid instance_id, std::optional<core::Uuid> at_message,
        core::Timestamp now, std::optional<core::Health> period);

// `backgrounds_at`: for each of `instance_ids`, the background under way at `at`, the newest start
// first; an instance with none is absent.
boost::asio::awaitable<std::expected<std::map<core::Uuid, EventRecord>, Error>>
backgrounds_at(Pool pool, std::vector<core::Uuid> instance_ids, core::Timestamp at);

// `unexplained_offline`: the instance's newest event among `offline` that ended by `at`, while
// this session holds a user row ghosted inside it and no assistant row with text after it.
boost::asio::awaitable<std::expected<std::optional<EventRecord>, Error>>
unexplained_offline(Pool pool, core::Uuid session_id, core::Uuid instance_id, core::Timestamp at,
                    std::vector<core::EventKind> offline);

// `just_woke`: whether the newest event this session placed among `EventKind_WAKES_FROM` ended by
// `at`, no more than `WOKE_WITHIN_HOURS` before it, and the session holds no assistant row with
// text after its end.
boost::asio::awaitable<std::expected<bool, Error>>
just_woke(Pool pool, core::Uuid session_id, core::Uuid instance_id, core::Timestamp at);

// `unreturned_separation`: the newest `taking_space` an accepted choice of this session points at
// that ended by `at`, while the session holds no assistant row with text after it; the flag says
// whether a user row was ghosted inside it.
boost::asio::awaitable<std::expected<std::optional<std::pair<EventRecord, bool>>, Error>>
unreturned_separation(Pool pool, core::Uuid session_id, core::Uuid instance_id, core::Timestamp at);

// `unresolved_scare`: the false alarm told in this session that ended last by `at`, while the
// session holds no assistant row with text after it.
boost::asio::awaitable<std::expected<std::optional<EventRecord>, Error>>
unresolved_scare(Pool pool, core::Uuid session_id, core::Uuid instance_id, core::Timestamp at);

} // namespace eros::store::repo::events
