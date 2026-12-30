// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `ChatRepo` (`chat.rs`): chat sessions and their messages. The functions upstream
// runs on `&PgPool` take the pool and run each statement, or their transaction, on a connection
// acquired from it; the one upstream runs inside a caller's transaction takes that connection.
// Each runs on the pool's or the connection's execution context, which must outlive it.

#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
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

// `ChatMessageSlim`: the columns a history viewer renders.
struct ChatMessageSlim {
  core::Uuid id;
  std::string role;
  std::string content;
  core::Timestamp sent_at;
  std::optional<std::string> client_msg_id;
  std::optional<std::string> channel;
  std::optional<core::Timestamp> read_at;
  std::optional<std::string> reaction;
  std::optional<core::Timestamp> reacted_at;
  // Whether `metadata.image` is present, a JSON null included.
  bool image = false;
  // `metadata.reply_to_message_id` as stored: text, which the caller parses.
  std::optional<std::string> reply_to_message_id;
  // `metadata.action` as stored, `response` included.
  std::optional<core::Value> action;
  // `metadata.proactive` as stored.
  std::optional<std::string> proactive;
  std::optional<core::Uuid> user_message_id;
  std::optional<core::Uuid> speaker_session_id;

  bool operator==(const ChatMessageSlim&) const = default;
};

std::expected<ChatMessageSlim, Error> from_row(const Row& row,
                                               std::type_identity<ChatMessageSlim> type);

// `NeedsRating`: a needs rating and when it was made; with an anchor, also the anchor's `sent_at`.
struct NeedsRating {
  core::Needs needs;
  core::Timestamp rated_at;
  std::optional<core::Timestamp> anchor_at;

  bool operator==(const NeedsRating&) const = default;
};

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

// `ProactiveInsert`: one row she sends on her own, `assistant_action_type = 'proactive'` with no
// `user_message_id`. A dated greeting's `metadata` carries `local_date`, an opener's `open_key`:
// what each insert is unique on.
struct ProactiveInsert {
  core::Uuid id;
  std::string content;
  std::optional<std::string> generation_id;
  core::Value metadata;
  std::optional<core::Value> llm_attempts;
  std::optional<core::Value> gateway_errors;
};

// `VoiceUserInsert`.
struct VoiceUserInsert {
  struct Inserted {
    core::Uuid message_id;
    bool operator==(const Inserted&) const = default;
  };
  // The row already stored under the `client_msg_id`, whatever its channel.
  struct Duplicate {
    core::Uuid message_id;
    bool operator==(const Duplicate&) const = default;
  };

  std::variant<Inserted, Duplicate> value;

  bool operator==(const VoiceUserInsert&) const = default;
};

// `VoiceTurnRepair`: what the repair gate needs to know about one voice turn.
struct VoiceTurnRepair {
  // An assistant reply already exists.
  bool has_reply = false;
  // The turn was interrupted on purpose.
  bool interrupted = false;
  // The stored utterance, which a repair regenerates from.
  std::string content;

  bool operator==(const VoiceTurnRepair&) const = default;
};

// `LatestTurnLookup`.
struct LatestTurnLookup {
  // No voice user row with the `client_msg_id` in the session.
  struct NotFound {
    bool operator==(const NotFound&) const = default;
  };
  // Found, but a newer voice user turn exists.
  struct Stale {
    bool operator==(const Stale&) const = default;
  };
  struct Latest {
    core::Uuid message_id;
    bool operator==(const Latest&) const = default;
  };

  std::variant<NotFound, Stale, Latest> value;

  bool operator==(const LatestTurnLookup&) const = default;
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

// `replay_chain`: the assistant rows answering `user_message_id`, oldest first.
boost::asio::awaitable<std::expected<std::vector<ReplayMessage>, Error>>
replay_chain(Pool pool, core::Uuid user_message_id);

// `insert_instruction_row`: an image-edit instruction as a user row quoting `source_message_id`;
// its id.
boost::asio::awaitable<std::expected<core::Uuid, Error>>
insert_instruction_row(Pool pool, core::Uuid session_id, std::string instruction,
                       core::Uuid source_message_id);

// `nudge_sent_at_after`: `row_id`'s `sent_at` moved to at least 1 microsecond after `after_id`'s.
boost::asio::awaitable<std::expected<void, Error>> nudge_sent_at_after(Pool pool, core::Uuid row_id,
                                                                       core::Uuid after_id);

// `insert_instruction_turn`: the instruction row and the assistant row answering it, sent at least
// 1 microsecond later, with one `last_active_at` bump, in one transaction; the user row's id.
boost::asio::awaitable<std::expected<core::Uuid, Error>>
insert_instruction_turn(Pool pool, core::Uuid session_id, std::string instruction,
                        core::Uuid source_message_id, AssistantInsert row);

// Defined in `chat_history.cpp`.

// `history_through`: the newest `limit` rows sent at or before `at`, oldest first.
boost::asio::awaitable<std::expected<std::vector<ChatMessage>, Error>>
history_through(Pool pool, core::Uuid session_id, core::Timestamp at, std::int64_t limit);

// `group_history_for_turn`: a group turn's transcript for one speaker, oldest first: the newest
// `limit` rows at or before the turn's user row, then the assistant rows already answering it.
boost::asio::awaitable<std::expected<std::vector<ChatMessage>, Error>>
group_history_for_turn(Pool pool, core::Uuid group_session_id, core::Uuid anchor_id,
                       std::int64_t limit);

// `latest_needs`: the newest needs rating of `instance_id` across its sessions, with `before`
// strictly before that row; none when there is none or it does not parse.
boost::asio::awaitable<std::expected<std::optional<NeedsRating>, Error>>
latest_needs(Pool pool, core::Uuid instance_id, std::optional<core::Uuid> before);

// `history_slim`: the newest `limit` rows by `(sent_at, id)` after skipping `offset`, oldest first.
boost::asio::awaitable<std::expected<std::vector<ChatMessageSlim>, Error>>
history_slim(Pool pool, core::Uuid session_id, std::int64_t limit, std::int64_t offset);

// `history_slim_before`: the newest `limit` rows strictly older than `before` by `(sent_at, id)`,
// oldest first; none when `before` is not a row of the session.
boost::asio::awaitable<std::expected<std::optional<std::vector<ChatMessageSlim>>, Error>>
history_slim_before(Pool pool, core::Uuid session_id, core::Uuid before, std::int64_t limit);

// `history_slim_after`: the oldest `limit` rows strictly newer than `after`, oldest first; none
// when `after` is not a row of the session.
boost::asio::awaitable<std::expected<std::optional<std::vector<ChatMessageSlim>>, Error>>
history_slim_after(Pool pool, core::Uuid session_id, core::Uuid after, std::int64_t limit);

// `history_slim_around`: up to `(limit - 1) / 2` rows older than `around`, the row itself, and up
// to the rest newer, oldest first (`limit >= 1`). A short side is not made up from the other. None
// when `around` is not a row of the session.
boost::asio::awaitable<std::expected<std::optional<std::vector<ChatMessageSlim>>, Error>>
history_slim_around(Pool pool, core::Uuid session_id, core::Uuid around, std::int64_t limit);

// `list_sessions`: a user's live text and voice sessions, most recently active first.
boost::asio::awaitable<std::expected<std::vector<ChatSession>, Error>>
list_sessions(Pool pool, core::Uuid user_id);

// `recent_product_qa_pairs`: up to `limit` recent (question, answer) pairs of the product-QA
// channel sent before `message_id`'s row, oldest first.
boost::asio::awaitable<std::expected<std::vector<std::pair<std::string, std::string>>, Error>>
recent_product_qa_pairs(Pool pool, core::Uuid session_id, core::Uuid message_id,
                        std::uint8_t limit);

// `strip_accepted_between`: whether she accepted an `ask_strip` or a `strip` on a user's message of
// any session of `instance_id` sent from `since` to `by`, both included.
boost::asio::awaitable<std::expected<bool, Error>> strip_accepted_between(Pool pool,
                                                                          core::Uuid instance_id,
                                                                          core::Timestamp since,
                                                                          core::Timestamp by);

// Defined in `chat_marks.cpp`: writes to one stored row.

// `set_reaction`: the user's reaction on an assistant row and when it was set; the current emoji
// again keeps its time. None when the row is no assistant row.
boost::asio::awaitable<std::expected<std::optional<std::pair<std::string, core::Timestamp>>, Error>>
set_reaction(Pool pool, core::Uuid message_id, std::string emoji);

// `set_character_reaction_if_live`: her reaction on a user row of the session that has none, under
// the live session's lock. Whether it was written.
boost::asio::awaitable<std::expected<bool, Error>>
set_character_reaction_if_live(Pool pool, core::Uuid session_id, core::Uuid message_id,
                               std::string emoji);

// `clear_reaction`: the reaction of an assistant row removed.
boost::asio::awaitable<std::expected<void, Error>> clear_reaction(Pool pool, core::Uuid message_id);

// `set_needs`: the judge's rating stored as the user row's `metadata.needs`.
boost::asio::awaitable<std::expected<void, Error>> set_needs(Pool pool, core::Uuid user_message_id,
                                                             core::Needs needs);

// `mark_user_message_product_qa`: `channel = 'product_qa'` on a user row that has no channel.
boost::asio::awaitable<std::expected<void, Error>>
mark_user_message_product_qa(Pool pool, core::Uuid user_message_id);

// `mark_session_read`: `read_at` set on every unread row of the session the user did not write;
// how many it set.
boost::asio::awaitable<std::expected<std::uint64_t, Error>>
mark_session_read(Pool pool, core::Uuid session_id);

// `mark_user_message_consumed`: `read_at` set on a user row that has none.
boost::asio::awaitable<std::expected<void, Error>>
mark_user_message_consumed(Pool pool, core::Uuid user_message_id);

// `set_user_input_rewrite`: the input filter's rewrite on a user row, whose `content` stays; a
// `reason` that is not blank is stored as `filter_triggers = {"reason": ...}`.
boost::asio::awaitable<std::expected<void, Error>>
set_user_input_rewrite(Pool pool, core::Uuid user_message_id, std::string pre_filter_content,
                       std::string filter_model, std::optional<std::string> reason,
                       std::optional<std::string> f_generation_id);

// `set_user_llm_failures`: the input filter's failed attempts on a user row.
boost::asio::awaitable<std::expected<void, Error>>
set_user_llm_failures(Pool pool, core::Uuid user_message_id,
                      std::optional<core::Value> llm_attempts,
                      std::optional<core::Value> gateway_errors);

// `set_user_image_vision`: `vision`, `vision_model` and `vision_generation_id` merged into a user
// row's metadata.
boost::asio::awaitable<std::expected<void, Error>>
set_user_image_vision(Pool pool, core::Uuid user_message_id, core::Value vision,
                      std::string vision_model, std::optional<std::string> generation_id);

// `merge_assistant_image_meta`: `image` merged into the metadata of an assistant row of the
// session.
boost::asio::awaitable<std::expected<void, Error>> merge_assistant_image_meta(Pool pool,
                                                                              core::Uuid session_id,
                                                                              core::Uuid message_id,
                                                                              core::Value image);

// `insert_product_qa_assistant_message`: a product answer, an assistant row on the `product_qa`
// channel.
boost::asio::awaitable<std::expected<void, Error>> insert_product_qa_assistant_message(
    Pool pool, core::Uuid session_id, core::Uuid user_message_id, core::Uuid id,
    std::string content, std::optional<std::string> generation_id, bool truncated,
    std::optional<core::Value> llm_attempts, std::optional<core::Value> gateway_errors);

// Defined in `chat_proactive.cpp`.

// `insert_proactive_message`: a dated greeting (holiday or birthday), with a `last_active_at` bump;
// none, and nothing written, when one for the same `metadata.local_date` exists or a message other
// than a dated greeting was sent in the session at or after `since`.
boost::asio::awaitable<std::expected<std::optional<ChatMessage>, Error>>
insert_proactive_message(Pool pool, core::Uuid session_id, core::Timestamp since,
                         ProactiveInsert row);

// `insert_open_message`: an opener, unique on `metadata.open_key`, under the same condition.
boost::asio::awaitable<std::expected<std::optional<ChatMessage>, Error>>
insert_open_message(Pool pool, core::Uuid session_id, core::Timestamp since, ProactiveInsert row);

// `proactive_greeting_on`: the greeting written for the session and the user's local date.
boost::asio::awaitable<std::expected<std::optional<ChatMessage>, Error>>
proactive_greeting_on(Pool pool, core::Uuid session_id, std::string local_date);

// `open_message`: the opener written in the session under `open_key`.
boost::asio::awaitable<std::expected<std::optional<ChatMessage>, Error>>
open_message(Pool pool, core::Uuid session_id, std::string open_key);

// `has_message_since`: whether a row other than a dated greeting was sent in the session at or
// after `since`.
boost::asio::awaitable<std::expected<bool, Error>>
has_message_since(Pool pool, core::Uuid session_id, core::Timestamp since);

// Defined in `chat_voice.cpp`.

// `insert_voice_user_message`: a voice user turn, once per `client_msg_id`; only a fresh row bumps
// `last_active_at`.
boost::asio::awaitable<std::expected<VoiceUserInsert, Error>>
insert_voice_user_message(Pool pool, core::Uuid session_id, std::string content,
                          std::string client_msg_id, std::optional<core::Value> metadata);

// `insert_voice_assistant_message`: the voice reply to `user_message_id`, one row per turn, with a
// `last_active_at` bump. A second write replaces the row's text and audit, but only its audit once
// the row carries the interrupt marker; `metadata` stays the first writer's. Nothing is inserted
// for a turn interrupted before anything was played.
boost::asio::awaitable<std::expected<void, Error>> insert_voice_assistant_message(
    Pool pool, core::Uuid session_id, core::Uuid user_message_id, core::Uuid id,
    std::string content, std::optional<std::string> generation_id, bool truncated,
    std::optional<core::Value> metadata, std::optional<core::Value> llm_attempts,
    std::optional<core::Value> gateway_errors);

// `latest_sibling_voice_session`: the pair's most recently active live voice session other than
// `exclude_session_id`.
boost::asio::awaitable<std::expected<std::optional<ChatSession>, Error>>
latest_sibling_voice_session(Pool pool, core::Uuid user_id, core::Uuid instance_id,
                             core::Uuid exclude_session_id);

// `set_voice_bootstrap`: `metadata.voice_bootstrap` written once; 1 when this call wrote it, 0 when
// the session has one already.
boost::asio::awaitable<std::expected<std::uint64_t, Error>>
set_voice_bootstrap(Pool pool, core::Uuid session_id, core::Value snapshot);

// `voice_turn_repair_state`: none when the row is no voice user row.
boost::asio::awaitable<std::expected<std::optional<VoiceTurnRepair>, Error>>
voice_turn_repair_state(Pool pool, core::Uuid user_message_id);

// `resolve_latest_voice_user_turn`: the voice user row sent under `client_msg_id`, and whether it
// is the session's newest one.
boost::asio::awaitable<std::expected<LatestTurnLookup, Error>>
resolve_latest_voice_user_turn(Pool pool, core::Uuid session_id, std::string client_msg_id);

// `upsert_voice_interrupt`: the user row marked `metadata.voice_interrupt`, and the reply cut to
// `spoken_text`, inserted as `candidate_assistant_id` when there is none. With no `spoken_text` an
// existing reply is only marked and none is inserted. The reply's id, if there is one.
boost::asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
upsert_voice_interrupt(Pool pool, core::Uuid session_id, core::Uuid user_message_id,
                       core::Uuid candidate_assistant_id, std::string spoken_text);

} // namespace eros::store::repo::chat
