// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `ChatQueueRepo` (`chat_queue.rs`): the turn queue. Each function takes the pool and
// runs its statement, or its transaction, on a connection acquired from it, on the pool's
// execution context.

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace eros::store::repo::chat_queue {

// `EnqueueOutcome`.
struct EnqueueOutcome {
  struct Queued {
    core::Uuid user_message_id;
    core::Uuid queue_id;
    bool operator==(const Queued&) const = default;
  };
  // The duplicate's queue row is pending or claimed, or there is none.
  struct AlreadyQueued {
    core::Uuid user_message_id;
    bool operator==(const AlreadyQueued&) const = default;
  };
  // The duplicate was answered or ghosted.
  struct AlreadyCompleted {
    core::Uuid user_message_id;
    bool operator==(const AlreadyCompleted&) const = default;
  };
  // The duplicate's queue row is terminally `failed`.
  struct Failed {
    core::Uuid user_message_id;
    bool operator==(const Failed&) const = default;
  };
  // The session holds `pending_cap` unfinished turns; nothing was written.
  struct DepthExceeded {
    bool operator==(const DepthExceeded&) const = default;
  };

  std::variant<Queued, AlreadyQueued, AlreadyCompleted, Failed, DepthExceeded> value;

  bool operator==(const EnqueueOutcome&) const = default;
};

// `ClaimedEnqueueOutcome`: `UpsertUserOutcome` with the duplicate split by its queue row's status.
struct ClaimedEnqueueOutcome {
  // The user row and its queue row, born claimed.
  struct Claimed {
    core::Uuid user_message_id;
    core::Uuid queue_id;
    bool operator==(const Claimed&) const = default;
  };
  struct Replay {
    core::Uuid user_message_id;
    bool ghost = false;
    std::vector<chat::ReplayMessage> assistant_chain;
    bool operator==(const Replay&) const = default;
  };
  // The duplicate's queue row is pending or claimed, or there is none.
  struct DuplicateInProgress {
    core::Uuid user_message_id;
    bool operator==(const DuplicateInProgress&) const = default;
  };
  // The duplicate's queue row is terminally `failed`.
  struct DuplicateFailed {
    core::Uuid user_message_id;
    bool operator==(const DuplicateFailed&) const = default;
  };

  std::variant<Claimed, Replay, DuplicateInProgress, DuplicateFailed> value;

  bool operator==(const ClaimedEnqueueOutcome&) const = default;
};

// `ClaimedTurn`: a claimed queue row, ready to drive.
struct ClaimedTurn {
  core::Uuid queue_id;
  core::Uuid session_id;
  core::Uuid user_message_id;
  core::Uuid user_id;
  std::int32_t attempts = 0;
  std::optional<core::Value> params;

  bool operator==(const ClaimedTurn&) const = default;
};

// `ReapedTurn`: a stale claim that went `failed`.
struct ReapedTurn {
  core::Uuid queue_id;
  core::Uuid session_id;
  core::Uuid user_message_id;

  bool operator==(const ReapedTurn&) const = default;
};

// `enqueue_user_message`: the user row and a `pending` queue row in one transaction; a send already
// stored writes nothing, nor does one past `pending_cap` pending and claimed turns of the session.
boost::asio::awaitable<std::expected<EnqueueOutcome, Error>>
enqueue_user_message(Pool pool, core::Uuid session_id, std::string content,
                     std::string client_msg_id, std::string role,
                     std::optional<core::Value> metadata, core::Uuid user_id, core::Value params,
                     std::int64_t pending_cap);

// `enqueue_user_message_claimed`: the user row and a queue row born `claimed` (attempt 1), in one
// transaction; a send already stored is answered from what is stored and writes nothing.
boost::asio::awaitable<std::expected<ClaimedEnqueueOutcome, Error>> enqueue_user_message_claimed(
    Pool pool, core::Uuid session_id, std::string content, std::string client_msg_id,
    std::string role, std::optional<core::Value> metadata, core::Uuid user_id, core::Value params);

// `claim_next`: one turn claimed, its attempts counted: the newest pending row of the session whose
// newest pending row has waited longest, among the sessions with nothing claimed; none when there
// is none.
boost::asio::awaitable<std::expected<std::optional<ClaimedTurn>, Error>> claim_next(Pool pool);

// `mark_done`.
boost::asio::awaitable<std::expected<void, Error>> mark_done(Pool pool, core::Uuid queue_id);

// `release`: the queue row back to `pending` with `error`, its attempts kept.
boost::asio::awaitable<std::expected<void, Error>> release(Pool pool, core::Uuid queue_id,
                                                           std::string error);

// `mark_failed_with_notice`: the queue row goes `failed` with `error`, and its session gets a
// `system_error` row bound to the driving message, with a `last_active_at` bump, in one
// transaction. A queue id that matches nothing writes nothing.
boost::asio::awaitable<std::expected<void, Error>>
mark_failed_with_notice(Pool pool, core::Uuid queue_id, std::string error,
                        std::string notice_content);

// `reap_stale`: the claims older than `stale`, in one transaction: those with `max_attempts` or
// more go `failed`, each with a `system_error` row bound to its driving message, and the rest go
// back to `pending`. The failed ones.
boost::asio::awaitable<std::expected<std::vector<ReapedTurn>, Error>>
reap_stale(Pool pool, std::chrono::duration<double> stale, std::int32_t max_attempts,
           std::string notice_content);

} // namespace eros::store::repo::chat_queue
