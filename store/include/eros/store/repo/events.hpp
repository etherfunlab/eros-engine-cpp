// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `EventRepo` (`events.rs`): life events, one row each in `engine.persona_events`. A
// row of a kind this build does not know reads as no event.

#include "eros/core/cycle.hpp"
#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace eros::store::repo::events {

// `EventRecord`. `session_id` is where the event was drawn and told, `message_id` the message that
// told it, or for a together kind the user's message that asked; `text` and `fkk` are read from
// that message's action by `current` only.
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

// `end_intimate_after_message`: every event of the instance of a kind in
// `EventKind_ENDS_ON_CHEMISTRY_DROP` that started before `message_id` was sent and is under way at
// `at` ends at `at`, in its own transaction under the instance's lock; the rows ended.
boost::asio::awaitable<std::expected<std::uint64_t, Error>>
end_intimate_after_message(Pool pool, core::Uuid instance_id, core::Uuid message_id,
                           core::Timestamp at);

// `recent`: the instance's events started at or after `since`, newest first.
boost::asio::awaitable<std::expected<std::vector<EventRecord>, Error>>
recent(Pool pool, core::Uuid instance_id, core::Timestamp since);

// `current`: the events under way at `at_message`'s `sent_at`, or at `now` without one, and for a
// persona with a period (`period`) the cycle state there. A foreground that points at a user's
// message gets its action's text and `fkk`.
boost::asio::awaitable<std::expected<CurrentEvents, Error>>
current(Pool pool, core::Uuid instance_id, std::optional<core::Uuid> at_message,
        core::Timestamp now, std::optional<core::Health> period);

// `unexplained_offline`: the instance's newest event among `offline` that ended by `at`, while
// this session holds a user row ghosted inside it and no assistant row with text after it.
boost::asio::awaitable<std::expected<std::optional<EventRecord>, Error>>
unexplained_offline(Pool pool, core::Uuid session_id, core::Uuid instance_id, core::Timestamp at,
                    std::vector<core::EventKind> offline);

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
