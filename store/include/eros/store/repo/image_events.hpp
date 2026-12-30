// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `ImageComposeEventRepo` and `ChatVisionEventRepo` (`image_events.rs`): the append-only
// audits of the image composer (`engine.chat_images_events`) and of the describe calls
// (`engine.chat_vision_events`).

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>

namespace eros::store::repo::image_events {

// `ImageComposeEventInsert`: one call of the image composer. `inputs` holds the composer's slots,
// an absent one as the empty string. `subject` and `caption` are the composer's own output, none
// unless `status` is `ok`; `composed_prompt` may be set on a failed compose, whose portrait
// fallback still has a prompt.
struct ImageComposeEventInsert {
  std::string source;
  core::Uuid user_id;
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::optional<core::Uuid> instance_id = {};
  std::optional<core::Uuid> session_id = {};
  std::string status;
  core::Value inputs;
  std::optional<std::string> subject = {};
  std::optional<std::string> caption = {};
  std::optional<std::string> composed_prompt = {};
  std::optional<std::string> variant = {};
  // What the generation's `record` returned.
  std::optional<std::string> generation_id = {};
  // The models called; 0 when the task is not configured.
  std::int16_t attempts = 0;
  // Why the last attempt failed; none when `status` is `ok`.
  std::optional<std::string> last_failure = {};
  std::optional<core::Value> llm_attempts = {};
  std::optional<core::Value> gateway_errors = {};
  // NOLINTEND(readability-redundant-member-init)
};

// `LastWorn`: what an instance wore in her last picture inside a window: the clothing slot as the
// composer was sent it (empty for a `wear` row whose slot was left to the composer), who dressed
// her, the style she changed into, and the whole minutes between that picture and the turn.
struct LastWorn {
  std::string clothing;
  std::optional<std::string> source;
  std::optional<std::string> wear;
  std::int32_t minutes = 0;

  bool operator==(const LastWorn&) const = default;
};

// `ChatVisionEventInsert`: one describe call over a picture the user sent. `message_id` is the
// user row that carries it.
struct ChatVisionEventInsert {
  core::Uuid user_id;
  core::Uuid session_id;
  core::Uuid message_id;
  std::string status;
  std::string image_url;
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::optional<core::Value> vision = {};
  // What the generation's `record` returned.
  std::optional<std::string> generation_id = {};
  // The models called; 0 when `[tasks.chat_vision]` is not configured.
  std::int16_t attempts = 0;
  // None when `status` is `ok`.
  std::optional<std::string> last_failure = {};
  std::optional<core::Value> llm_attempts = {};
  std::optional<core::Value> gateway_errors = {};
  // NOLINTEND(readability-redundant-member-init)
};

// `last_worn`: the newest picture of `instance_id`, in any session and of any source, taken in the
// `window_minutes` before the turn's moment (the lower edge included) and strictly before it,
// whose clothing slot is not empty or which carries a `wear`. The moment is the `sent_at` of
// `driving_message`, else `now`; with neither there is no moment, and no row.
boost::asio::awaitable<std::expected<std::optional<LastWorn>, Error>>
last_worn(Pool pool, core::Uuid instance_id, std::optional<core::Uuid> driving_message,
          std::optional<core::Timestamp> now, std::int32_t window_minutes);

// `composed_prompt_in_session`: the prompt recorded on a compose event of `session_id`. None when
// the event is another session's, is gone, or has no prompt.
boost::asio::awaitable<std::expected<std::optional<std::string>, Error>>
composed_prompt_in_session(Pool pool, core::Uuid event_id, core::Uuid session_id);

// `inputs_in_session`: what a compose event of `session_id` was given. None when the event is
// another session's or is gone.
boost::asio::awaitable<std::expected<std::optional<core::Value>, Error>>
inputs_in_session(Pool pool, core::Uuid event_id, core::Uuid session_id);

// `ImageComposeEventRepo::record`: appends one row and returns its id, the one link from the
// message to it (`metadata.image.compose_event_id`).
boost::asio::awaitable<std::expected<core::Uuid, Error>> record(Pool pool,
                                                                ImageComposeEventInsert ev);

// `ChatVisionEventRepo::record`: appends one row.
boost::asio::awaitable<std::expected<void, Error>> record(Pool pool, ChatVisionEventInsert ev);

} // namespace eros::store::repo::image_events
