// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `ChatRepo` (`chat.rs`): chat sessions and their messages. The functions upstream
// runs on `&PgPool` take the pool and run each statement, or their transaction, on a connection
// acquired from it; the one upstream runs inside a caller's transaction takes that connection.
// Each runs on the pool's or the connection's execution context, which must outlive it.

#include "eros/core/json.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace eros::store::repo::chat {

// `ChatSession`, read by column name from `engine.chat_sessions`.
struct ChatSession {
  core::Uuid id;
  core::Uuid user_id;
  std::optional<core::Uuid> instance_id;
  bool is_converted = false;
  core::Timestamp last_active_at;
  core::Value metadata;
  // 'text', 'voice', 'group' or 'activity'.
  std::string channel;
  // `#[sqlx(default)]`: none when the row has no such column.
  std::optional<std::string> title;
  std::optional<core::Timestamp> classified_at;
  std::optional<core::Timestamp> classification_claimed_at;
  core::Timestamp created_at;

  bool operator==(const ChatSession&) const = default;
};

std::expected<ChatSession, Error> from_row(const Row& row, std::type_identity<ChatSession> type);

// `ChatMessage`, read by column name from `engine.chat_messages`.
struct ChatMessage {
  core::Uuid id;
  core::Uuid session_id;
  std::string role;
  std::string content;
  core::Timestamp sent_at;
  std::optional<std::string> client_msg_id;
  bool ghost_decision = false;
  std::optional<core::Uuid> user_message_id;
  std::optional<core::Uuid> continues_from_message_id;
  bool truncated = false;
  std::optional<std::string> generation_id;
  std::optional<std::string> assistant_action_type;
  std::optional<std::string> channel;
  std::optional<std::string> pre_filter_content;
  std::optional<core::Value> metadata;
  std::optional<core::Timestamp> read_at;
  // `#[sqlx(default)]`, as are `reaction` and `reacted_at`.
  std::optional<core::Uuid> speaker_session_id;
  std::optional<std::string> reaction;
  std::optional<core::Timestamp> reacted_at;

  bool operator==(const ChatMessage&) const = default;
};

std::expected<ChatMessage, Error> from_row(const Row& row, std::type_identity<ChatMessage> type);

// `ReplayMessage`: an assistant row and its generation's `model` and `usage`, from the columns
// `g_model` and `g_usage`.
struct ReplayMessage {
  ChatMessage msg;
  std::optional<std::string> model;
  std::optional<core::Value> usage;

  bool operator==(const ReplayMessage&) const = default;
};

std::expected<ReplayMessage, Error> from_row(const Row& row,
                                             std::type_identity<ReplayMessage> type);

// `ReactedMessage`: a row's reaction as the next reply turn renders it.
struct ReactedMessage {
  // `assistant` for a reaction of the user's, `user` for one of hers.
  std::string role;
  // A user row's effective text: the input filter's rewrite when it has one.
  std::string content;
  bool is_image = false;
  bool is_action = false;
  bool has_image_url = false;
  std::string reaction;

  bool operator==(const ReactedMessage&) const = default;
};

std::expected<ReactedMessage, Error> from_row(const Row& row,
                                              std::type_identity<ReactedMessage> type);

// `FilterAudit`: the five audit columns of a filtered assistant row.
struct FilterAudit {
  std::string pre_filter_content;
  std::string filter_model;
  // JSON `null` is written as SQL NULL.
  core::Value filter_triggers;
  std::string f_client_msg_id;
  std::optional<std::string> f_generation_id;
};

// `AssistantInsert`: one assistant row of a burst.
struct AssistantInsert {
  core::Uuid id;
  std::string content;
  std::string assistant_action_type;
  std::optional<core::Uuid> continues_from_message_id;
  bool truncated = false;
  std::optional<std::string> generation_id;
  // None writes the five audit columns as NULL.
  std::optional<FilterAudit> filter_audit;
  std::optional<core::Value> metadata;
  std::optional<core::Value> llm_attempts;
  std::optional<core::Value> gateway_errors;
  std::optional<core::Uuid> speaker_session_id;
};

// `UpsertUserOutcome`.
struct UpsertUserOutcome {
  // First time seeing `(session_id, client_msg_id)`.
  struct Inserted {
    core::Uuid message_id;
    bool operator==(const Inserted&) const = default;
  };
  // The original request completed: its assistant rows, oldest first, or none for a ghost.
  struct Replay {
    core::Uuid user_message_id;
    bool ghost = false;
    std::vector<ReplayMessage> assistant_chain;
    bool operator==(const Replay&) const = default;
  };
  // Same key, no assistant row and no ghost flag: the original request is in flight.
  struct DuplicateInProgress {
    core::Uuid user_message_id;
    bool operator==(const DuplicateInProgress&) const = default;
  };

  std::variant<Inserted, Replay, DuplicateInProgress> value;

  bool operator==(const UpsertUserOutcome&) const = default;
};

// `create_session_with_metadata`: a new session of `channel` with `metadata`, the inserted row.
boost::asio::awaitable<std::expected<ChatSession, Error>>
create_session_with_metadata(Pool pool, core::Uuid user_id, core::Uuid instance_id,
                             core::Value metadata, std::string channel);

// `get_session`: an archived session does not resolve.
boost::asio::awaitable<std::expected<std::optional<ChatSession>, Error>>
get_session(Pool pool, core::Uuid session_id);

// `resume_latest_session`: the most recently active live session of `channel` for the pair, its
// `last_active_at` bumped in the same statement; none when there is none.
boost::asio::awaitable<std::expected<std::optional<ChatSession>, Error>>
resume_latest_session(Pool pool, core::Uuid user_id, core::Uuid instance_id, std::string channel);

// `history`: the newest `limit` rows after skipping `offset`, oldest first.
boost::asio::awaitable<std::expected<std::vector<ChatMessage>, Error>>
history(Pool pool, core::Uuid session_id, std::int64_t limit, std::int64_t offset);

// `history_up_to`: the newest `limit` rows at or before the anchor in `(sent_at, id)` order,
// oldest first, so the anchor is last; empty for an anchor outside the session.
boost::asio::awaitable<std::expected<std::vector<ChatMessage>, Error>>
history_up_to(Pool pool, core::Uuid session_id, core::Uuid anchor_id, std::int64_t limit);

// `message_by_id_in_session`: none when `id` is not a row of `session_id`.
boost::asio::awaitable<std::expected<std::optional<ChatMessage>, Error>>
message_by_id_in_session(Pool pool, core::Uuid session_id, core::Uuid id);

// `reactions_since_previous_user_row`: the reactions set in the session after the newest user row
// sent before `user_message_id`'s and at or before that row's `sent_at`, oldest first;
// `product_qa` rows never count.
boost::asio::awaitable<std::expected<std::vector<ReactedMessage>, Error>>
reactions_since_previous_user_row(Pool pool, core::Uuid session_id, core::Uuid user_message_id);

// `user_action_metadata`: `metadata` of the newest `limit` text-channel user rows of the session
// and of its dates' sub-sessions, newest first; with `before`, only rows before that one.
boost::asio::awaitable<std::expected<std::vector<std::optional<core::Value>>, Error>>
user_action_metadata(Pool pool, core::Uuid session_id, std::optional<core::Uuid> before,
                     std::int64_t limit);

// `upsert_user_message_in_tx`: inside the caller's transaction, which it neither begins nor
// commits. A row already under `(session_id, client_msg_id)` is a replay, a ghost replay or a
// duplicate in progress; otherwise the row is inserted and the session's `last_active_at` bumped.
// The connection must outlive the returned operation.
boost::asio::awaitable<std::expected<UpsertUserOutcome, Error>>
upsert_user_message_in_tx(Connection& connection, core::Uuid session_id, std::string content,
                          std::string client_msg_id, std::string role,
                          std::optional<core::Value> metadata);

// `has_user_message`: whether the session holds a user row sent under `client_msg_id`.
boost::asio::awaitable<std::expected<bool, Error>>
has_user_message(Pool pool, core::Uuid session_id, std::string client_msg_id);

// `insert_assistant_batch`: the rows, answering `user_message_id`, and one `last_active_at` bump,
// in one transaction; nothing at all for no rows.
boost::asio::awaitable<std::expected<void, Error>>
insert_assistant_batch(Pool pool, core::Uuid session_id, core::Uuid user_message_id,
                       std::vector<AssistantInsert> rows);

// `mark_user_message_ghosted`: a user row's `ghost_decision` set; marking it again, or a row that
// is no user's, changes nothing.
boost::asio::awaitable<std::expected<void, Error>>
mark_user_message_ghosted(Pool pool, core::Uuid user_message_id);

// `latest_user_message`: the session's newest user row.
boost::asio::awaitable<std::expected<std::optional<ChatMessage>, Error>>
latest_user_message(Pool pool, core::Uuid session_id);

// `latest_scopes`: the scopes recorded on the newest assistant row of the session or of its dates'
// sub-sessions that carries both, her life-choice rows skipped; none when there is none or either
// fails to parse.
boost::asio::awaitable<
    std::expected<std::optional<std::pair<core::MemoryScope, core::AffinityScope>>, Error>>
latest_scopes(Pool pool, core::Uuid session_id);

} // namespace eros::store::repo::chat
