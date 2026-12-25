// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `VideoEventRepo` (`video_events.rs`): `engine.chat_video_events`, one row per
// video-prompt job, both the job and its audit.

#include "eros/core/json.hpp"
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
#include <type_traits>

namespace eros::store::repo::video_events {

// `VideoEvent`: a job as its reader needs it. `status` is `pending`, `ok` or `exhausted`.
struct VideoEvent {
  core::Uuid id;
  core::Uuid message_id;
  std::string status;
  std::optional<std::string> prompt;
  std::optional<std::string> last_failure;
  core::Timestamp created_at;
  std::optional<core::Timestamp> finished_at;
};

std::expected<VideoEvent, Error> from_row(const Row& row, std::type_identity<VideoEvent> type);

// `VideoEventFinish`: how a job ended. `status` is `ok` or `exhausted`; `prompt` is the model's,
// verbatim, none unless `ok`; `last_failure` is none on `ok`.
struct VideoEventFinish {
  std::string status;
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::optional<std::string> prompt = {};
  // What `record` returned for the generation that answered.
  std::optional<std::string> generation_id = {};
  // The models called.
  std::int16_t attempts = 0;
  std::optional<std::string> last_failure = {};
  std::optional<core::Value> llm_attempts = {};
  std::optional<core::Value> gateway_errors = {};
  // NOLINTEND(readability-redundant-member-init)
};

// `insert_pending_if_live`: inserts a `pending` job on the picture's message and returns its id, in
// one transaction that holds the session row. None, and nothing written, when the session is not
// live (`session_archive::lock_live_session`) or the message is not the session's.
boost::asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
insert_pending_if_live(Pool pool, core::Uuid session_id, core::Uuid message_id, core::Value inputs);

// `finish_if_live`: ends a `pending` job, in one transaction that holds the session row. False,
// and nothing written, when the session is not live, the job is not on one of its messages, the
// row is gone, or the job has already ended.
boost::asio::awaitable<std::expected<bool, Error>>
finish_if_live(Pool pool, core::Uuid session_id, core::Uuid id, VideoEventFinish f);

// `get`: the job `id` of the message `message_id`; none when it is another message's or does not
// exist.
boost::asio::awaitable<std::expected<std::optional<VideoEvent>, Error>>
get(Pool pool, core::Uuid id, core::Uuid message_id);

} // namespace eros::store::repo::video_events
