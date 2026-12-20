// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `LifeChoiceRepo` (`life_choices.rs`): choices the persona puts to the user, one row
// each in `engine.life_choices`. A choice waits 24 hours for an answer; its expiry is derived.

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

namespace eros::store::repo::life_choices {

// `LifeChoiceKind`: the stored `kind`.
enum class LifeChoiceKind : std::uint8_t {
  AskForSpace,
  SleepTogether,
  FallAsleepTogether,
  Propose,
  Confess,
  PartnerUp,
  BreakUp,
  TravelTogether,
  BatheTogether,
  EatTogether,
  FormalDinner,
  BailOut,
};

// The wire string stored in `engine.life_choices.kind`.
std::string_view as_str(LifeChoiceKind self);

std::optional<LifeChoiceKind> LifeChoiceKind_parse(std::string_view s);

// The wire `type` of the user's action that asks her the same thing the other way round:
// `sex_together`, `fall_asleep_together` or `propose`; none for every other kind.
std::optional<std::string_view> user_ask(LifeChoiceKind self);

// `LifeChoiceRecord`, read by column name.
struct LifeChoiceRecord {
  core::Uuid id;
  core::Uuid session_id;
  std::string kind;
  // `pending`, `accepted`, `declined` or `ignored`.
  std::string status;
  // The tier gap at ask time; `ask_for_space` alone carries one.
  std::optional<std::int16_t> tier_gap;
  core::Timestamp asked_at;
  std::optional<core::Timestamp> resolved_at;
  std::optional<core::Uuid> message_id;
  std::optional<core::Uuid> event_id;

  bool operator==(const LifeChoiceRecord&) const = default;
};

std::expected<LifeChoiceRecord, Error> from_row(const Row& row,
                                                std::type_identity<LifeChoiceRecord> type);

// `pending`: the session's unanswered choice that has not lapsed at `now`, the newest.
boost::asio::awaitable<std::expected<std::optional<LifeChoiceRecord>, Error>>
pending(Pool pool, core::Uuid session_id, core::Timestamp now);

// `pending_for_instance`: whether any session of the instance holds an unanswered choice that has
// not lapsed at `now`.
boost::asio::awaitable<std::expected<bool, Error>>
pending_for_instance(Pool pool, core::Uuid instance_id, core::Timestamp now);

// `resolve`: answer the choice with `status` at `now`, in its own transaction. None when it is no
// longer pending or has lapsed at `now`: the first answer wins.
boost::asio::awaitable<std::expected<std::optional<LifeChoiceRecord>, Error>>
resolve(Pool pool, core::Uuid choice_id, std::string status, core::Timestamp now);

// `streak_anchor`: where the session's next streak of judged turns starts, the latest of its
// newest choice's ask, answer and (for an accepted `ask_for_space`) separation end, and of its
// newest `relationship` event; none when there is neither.
boost::asio::awaitable<std::expected<std::optional<core::Timestamp>, Error>>
streak_anchor(Pool pool, core::Uuid session_id);

// `settled`: whether `kind` was ever accepted or ignored in the session, or she accepted the
// user's own ask of it there or in one of its dates' sub-sessions.
boost::asio::awaitable<std::expected<bool, Error>> settled(Pool pool, core::Uuid session_id,
                                                           LifeChoiceKind kind);

// `settled_since`: whether `kind` was accepted or ignored in the session after `since`.
boost::asio::awaitable<std::expected<bool, Error>>
settled_since(Pool pool, core::Uuid session_id, LifeChoiceKind kind, core::Timestamp since);

// `asked_since`: whether `kind` was asked in any session of the instance at or after `since`.
boost::asio::awaitable<std::expected<bool, Error>>
asked_since(Pool pool, core::Uuid instance_id, LifeChoiceKind kind, core::Timestamp since);

// `answered_since`: whether `kind` was accepted, declined or ignored in the session after
// `since`.
boost::asio::awaitable<std::expected<bool, Error>>
answered_since(Pool pool, core::Uuid session_id, LifeChoiceKind kind, core::Timestamp since);

} // namespace eros::store::repo::life_choices
