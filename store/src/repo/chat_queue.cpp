// SPDX-License-Identifier: MIT
#include "eros/store/repo/chat_queue.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace eros::store::repo::chat_queue {

namespace asio = boost::asio;

asio::awaitable<std::expected<EnqueueOutcome, Error>>
enqueue_user_message(Pool pool, core::Uuid session_id, std::string content,
                     std::string client_msg_id, std::string role,
                     std::optional<core::Value> metadata, core::Uuid user_id, core::Value params,
                     std::int64_t pending_cap) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An error past `begin` returns the connection inside the transaction, and the pool rolls it
  // back, as dropping sqlx's `Transaction` does.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto outcome = co_await chat::upsert_user_message_in_tx(
      **connection, session_id, std::move(content), std::move(client_msg_id), std::move(role),
      std::move(metadata));
  if (!outcome) {
    co_return std::unexpected(std::move(outcome.error()));
  }

  if (auto* inserted = std::get_if<chat::UpsertUserOutcome::Inserted>(&outcome->value)) {
    auto pending =
        co_await query_scalar<std::int64_t>(
            "SELECT count(*) FROM engine.chat_turn_queue WHERE session_id = $1 AND status IN "
            "('pending','claimed')")
            .bind(session_id)
            .fetch_one(**connection);
    if (!pending) {
      co_return std::unexpected(std::move(pending.error()));
    }
    if (*pending >= pending_cap) {
      auto rolled_back = co_await rollback(**connection);
      if (!rolled_back) {
        co_return std::unexpected(std::move(rolled_back.error()));
      }
      co_return EnqueueOutcome{EnqueueOutcome::DepthExceeded{}};
    }
    auto queue_id =
        co_await query_scalar<core::Uuid>(
            "INSERT INTO engine.chat_turn_queue (session_id, user_message_id, user_id, params) "
            "VALUES ($1, $2, $3, $4) RETURNING id")
            .bind(session_id)
            .bind(inserted->message_id)
            .bind(user_id)
            .bind(params)
            .fetch_one(**connection);
    if (!queue_id) {
      co_return std::unexpected(std::move(queue_id.error()));
    }
    auto committed = co_await commit(**connection);
    if (!committed) {
      co_return std::unexpected(std::move(committed.error()));
    }
    co_return EnqueueOutcome{
        EnqueueOutcome::Queued{
            .user_message_id = inserted->message_id,
            .queue_id = *queue_id,
        },
    };
  }

  if (auto* replay = std::get_if<chat::UpsertUserOutcome::Replay>(&outcome->value)) {
    auto committed = co_await commit(**connection);
    if (!committed) {
      co_return std::unexpected(std::move(committed.error()));
    }
    co_return EnqueueOutcome{EnqueueOutcome::AlreadyCompleted{replay->user_message_id}};
  }

  const core::Uuid user_message_id =
      std::get<chat::UpsertUserOutcome::DuplicateInProgress>(outcome->value).user_message_id;
  auto status = co_await query_scalar<std::string>(
                    "SELECT status FROM engine.chat_turn_queue WHERE user_message_id = $1")
                    .bind(user_message_id)
                    .fetch_optional(**connection);
  if (!status) {
    co_return std::unexpected(std::move(status.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  if (*status == "failed") {
    co_return EnqueueOutcome{EnqueueOutcome::Failed{user_message_id}};
  }
  // Pending or claimed, or a turn persisted before stream turns rode the queue, with no queue row.
  co_return EnqueueOutcome{EnqueueOutcome::AlreadyQueued{user_message_id}};
}

asio::awaitable<std::expected<ClaimedEnqueueOutcome, Error>> enqueue_user_message_claimed(
    Pool pool, core::Uuid session_id, std::string content, std::string client_msg_id,
    std::string role, std::optional<core::Value> metadata, core::Uuid user_id, core::Value params) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An error past `begin` returns the connection inside the transaction, and the pool rolls it
  // back, as dropping sqlx's `Transaction` does.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto outcome = co_await chat::upsert_user_message_in_tx(
      **connection, session_id, std::move(content), std::move(client_msg_id), std::move(role),
      std::move(metadata));
  if (!outcome) {
    co_return std::unexpected(std::move(outcome.error()));
  }

  if (auto* inserted = std::get_if<chat::UpsertUserOutcome::Inserted>(&outcome->value)) {
    auto queue_id = co_await query_scalar<core::Uuid>(
                        "INSERT INTO engine.chat_turn_queue (session_id, user_message_id, "
                        "user_id, params, status, claimed_at, attempts) VALUES ($1, $2, $3, $4, "
                        "'claimed', now(), 1) RETURNING id")
                        .bind(session_id)
                        .bind(inserted->message_id)
                        .bind(user_id)
                        .bind(params)
                        .fetch_one(**connection);
    if (!queue_id) {
      co_return std::unexpected(std::move(queue_id.error()));
    }
    auto committed = co_await commit(**connection);
    if (!committed) {
      co_return std::unexpected(std::move(committed.error()));
    }
    co_return ClaimedEnqueueOutcome{
        ClaimedEnqueueOutcome::Claimed{
            .user_message_id = inserted->message_id,
            .queue_id = *queue_id,
        },
    };
  }

  if (auto* replay = std::get_if<chat::UpsertUserOutcome::Replay>(&outcome->value)) {
    auto committed = co_await commit(**connection);
    if (!committed) {
      co_return std::unexpected(std::move(committed.error()));
    }
    co_return ClaimedEnqueueOutcome{
        ClaimedEnqueueOutcome::Replay{
            .user_message_id = replay->user_message_id,
            .ghost = replay->ghost,
            .assistant_chain = std::move(replay->assistant_chain),
        },
    };
  }

  const core::Uuid user_message_id =
      std::get<chat::UpsertUserOutcome::DuplicateInProgress>(outcome->value).user_message_id;
  auto status = co_await query_scalar<std::string>(
                    "SELECT status FROM engine.chat_turn_queue WHERE user_message_id = $1")
                    .bind(user_message_id)
                    .fetch_optional(**connection);
  if (!status) {
    co_return std::unexpected(std::move(status.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  if (*status == "failed") {
    co_return ClaimedEnqueueOutcome{ClaimedEnqueueOutcome::DuplicateFailed{user_message_id}};
  }
  // Pending or claimed: still generating. A turn without a queue row was persisted before stream
  // turns rode the queue, and gets the same answer.
  co_return ClaimedEnqueueOutcome{ClaimedEnqueueOutcome::DuplicateInProgress{user_message_id}};
}

asio::awaitable<std::expected<std::optional<ClaimedTurn>, Error>> claim_next(Pool pool) {
  using Claimed = std::tuple<core::Uuid, core::Uuid, core::Uuid, core::Uuid, std::int32_t,
                             std::optional<core::Value>>;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row =
      co_await query_as<Claimed>(
          "UPDATE engine.chat_turn_queue SET status = 'claimed', claimed_at = now(), attempts "
          "= attempts + 1 WHERE id = ( SELECT q.id FROM engine.chat_turn_queue q WHERE "
          "q.status = 'pending' AND NOT EXISTS ( SELECT 1 FROM engine.chat_turn_queue c WHERE "
          "c.session_id = q.session_id AND c.status = 'claimed') AND q.id = ( SELECT q2.id "
          "FROM engine.chat_turn_queue q2 WHERE q2.session_id = q.session_id AND q2.status = "
          "'pending' ORDER BY q2.created_at DESC, q2.id DESC LIMIT 1) ORDER BY q.created_at "
          "ASC LIMIT 1 FOR UPDATE SKIP LOCKED ) RETURNING id, session_id, user_message_id, "
          "user_id, attempts, params")
          .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return std::optional<ClaimedTurn>{};
  }
  auto& [queue_id, session_id, user_message_id, user_id, attempts, params] = **row;
  co_return std::optional<ClaimedTurn>{ClaimedTurn{
      .queue_id = queue_id,
      .session_id = session_id,
      .user_message_id = user_message_id,
      .user_id = user_id,
      .attempts = attempts,
      .params = std::move(params),
  }};
}

asio::awaitable<std::expected<void, Error>> mark_done(Pool pool, core::Uuid queue_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done = co_await query("UPDATE engine.chat_turn_queue SET status = 'done' WHERE id = $1")
                  .bind(queue_id)
                  .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<void, Error>> release(Pool pool, core::Uuid queue_id,
                                                    std::string error) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done =
      co_await query(
          "UPDATE engine.chat_turn_queue SET status = 'pending', claimed_at = NULL, last_error "
          "= $2 WHERE id = $1")
          .bind(queue_id)
          .bind(error)
          .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<void, Error>> mark_failed_with_notice(Pool pool, core::Uuid queue_id,
                                                                    std::string error,
                                                                    std::string notice_content) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return begun;
  }
  auto flipped = co_await query_as<std::tuple<core::Uuid, core::Uuid>>(
                     "UPDATE engine.chat_turn_queue SET status = 'failed', last_error = $2 WHERE "
                     "id = $1 RETURNING session_id, user_message_id")
                     .bind(queue_id)
                     .bind(error)
                     .fetch_optional(**connection);
  if (!flipped) {
    co_return std::unexpected(std::move(flipped.error()));
  }
  if (!*flipped) {
    co_return co_await commit(**connection);
  }
  const auto [session_id, user_message_id] = **flipped;
  // Bound to the turn that failed, like every assistant row.
  auto notice = co_await query("INSERT INTO engine.chat_messages (session_id, role, content, "
                               "user_message_id) VALUES ($1, 'system_error', $2, $3)")
                    .bind(session_id)
                    .bind(notice_content)
                    .bind(user_message_id)
                    .execute(**connection);
  if (!notice) {
    co_return std::unexpected(std::move(notice.error()));
  }
  auto bumped =
      co_await query("UPDATE engine.chat_sessions SET last_active_at = now() WHERE id = $1")
          .bind(session_id)
          .execute(**connection);
  if (!bumped) {
    co_return std::unexpected(std::move(bumped.error()));
  }
  co_return co_await commit(**connection);
}

asio::awaitable<std::expected<std::vector<ReapedTurn>, Error>>
reap_stale(Pool pool, std::chrono::duration<double> stale, std::int32_t max_attempts,
           std::string notice_content) {
  const double stale_secs = stale.count();
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An error past `begin` returns the connection inside the transaction, and the pool rolls it
  // back, as dropping sqlx's `Transaction` does.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto failed =
      co_await query_as<std::tuple<core::Uuid, core::Uuid, core::Uuid>>(
          "UPDATE engine.chat_turn_queue SET status = 'failed', last_error = 'stale claim: "
          "worker died mid-turn' WHERE status = 'claimed' AND claimed_at < now() - "
          "make_interval(secs => $1::float8) AND attempts >= $2 RETURNING id, session_id, "
          "user_message_id")
          .bind(stale_secs)
          .bind(max_attempts)
          .fetch_all(**connection);
  if (!failed) {
    co_return std::unexpected(std::move(failed.error()));
  }
  std::vector<ReapedTurn> reaped;
  // Each notice carries the driving message of its own turn: the two arrays are unnested in step.
  std::vector<core::Uuid> sessions;
  std::vector<core::Uuid> driving;
  for (const auto& [queue_id, session_id, user_message_id] : *failed) {
    reaped.push_back({
        .queue_id = queue_id,
        .session_id = session_id,
        .user_message_id = user_message_id,
    });
    sessions.push_back(session_id);
    driving.push_back(user_message_id);
  }
  if (!reaped.empty()) {
    auto notices =
        co_await query(
            "INSERT INTO engine.chat_messages (session_id, role, content, user_message_id) "
            "SELECT s, 'system_error', $3, m FROM unnest($1::uuid[], $2::uuid[]) AS t(s, m)")
            .bind(sessions)
            .bind(driving)
            .bind(notice_content)
            .execute(**connection);
    if (!notices) {
      co_return std::unexpected(std::move(notices.error()));
    }
    auto bumped =
        co_await query("UPDATE engine.chat_sessions SET last_active_at = now() WHERE id = ANY($1)")
            .bind(sessions)
            .execute(**connection);
    if (!bumped) {
      co_return std::unexpected(std::move(bumped.error()));
    }
  }
  auto released =
      co_await query(
          "UPDATE engine.chat_turn_queue SET status = 'pending', claimed_at = NULL, last_error "
          "= 'stale claim: worker died mid-turn' WHERE status = 'claimed' AND claimed_at < "
          "now() - make_interval(secs => $1::float8)")
          .bind(stale_secs)
          .execute(**connection);
  if (!released) {
    co_return std::unexpected(std::move(released.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return reaped;
}

} // namespace eros::store::repo::chat_queue
