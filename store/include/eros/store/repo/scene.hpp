// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `SceneEventRepo` (`scene.rs`): the rows of the scene director and the scene secretary,
// `engine.chat_scene_events`.

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace eros::store::repo::scene {

// `role` of a row written by the scene director (`pde_scene`).
inline constexpr std::string_view ROLE_DIRECTOR = "director";
// `role` of a row written by the scene secretary (`scene_extraction`).
inline constexpr std::string_view ROLE_SECRETARY = "secretary";

// `SceneEventInsert`: one call of either role that ran to an end. `message_id` is the user message
// the turn answers. `status` is `ok`, or `exhausted` when there was no answer. `scene` is the
// director's scene for the turn or the secretary's place after it, none without an answer.
// `payload` is the request's sections as sent, a director row's with `now`, `after` and `used`.
struct SceneEventInsert {
  core::Uuid instance_id;
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::optional<core::Uuid> session_id = {};
  std::optional<core::Uuid> message_id = {};
  std::string role;
  std::string status;
  std::optional<std::string> scene = {};
  core::Value payload;
  // The answering attempt's generation, or the last attempt that answered.
  std::optional<std::string> generation_id = {};
  std::optional<core::Value> llm_attempts = {};
  std::optional<core::Value> gateway_errors = {};
  // NOLINTEND(readability-redundant-member-init)
};

// `record`: appends one row and returns its id.
boost::asio::awaitable<std::expected<core::Uuid, Error>> record(Pool pool, SceneEventInsert row);

// `record_if_live`: `record`, only while `live_session_id` is live, in one transaction that holds
// the session row (`session_archive::lock_live_session`); none, and nothing written, otherwise.
// With `place`, the place is written in the same transaction, stamped by `row.message_id`; a later
// turn that already holds the place keeps it, and the row is appended all the same.
boost::asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
record_if_live(Pool pool, core::Uuid live_session_id, SceneEventInsert row,
               std::optional<std::string> place);

} // namespace eros::store::repo::scene
