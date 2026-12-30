// SPDX-License-Identifier: MIT
#pragma once

// `ChatRepo::set_action_response` of upstream's `chat.rs`: her answer to the action on a user's
// message, with everything the answer writes. It is apart from `chat.hpp`, whose types the events
// it places are built on.

#include "eros/core/affinity.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/events.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>

namespace eros::store::repo::chat {

// The status ask an action puts: the session whose relationship the answer settles, and the tuning
// that write reads.
struct ActionStatusAsk {
  core::Uuid session_id;
  core::StatusAsk ask{};
  core::AffinityTuning tuning;
};

// `set_action_response`: store `response` under the message's `metadata.action.response`, and in
// the same transaction
// - on an accept, place `place`, once for its `event_key` and never while a date of the instance is
//   on;
// - settle the relationship of `relationship`'s session under its row's lock, unless its status is
//   no longer one the ask is put from or the session has no affinity row;
// - add the item of an accepted gift, once, or take it away on a refusal;
// - on an accept, write the moment the action leaves in the journal, dated in `journal_tz` (UTC
//   without one), once for its `dedup_key`.
// A message without an action keeps its metadata. True when an accepted break-up carried the felt
// chemistry tier down.
boost::asio::awaitable<std::expected<bool, Error>>
set_action_response(Pool pool, core::Uuid user_message_id, core::ActionResponse response,
                    core::Uuid instance_id, std::optional<core::tz::Zone> journal_tz,
                    std::optional<events::NewEvent> place,
                    std::optional<ActionStatusAsk> relationship);

} // namespace eros::store::repo::chat
