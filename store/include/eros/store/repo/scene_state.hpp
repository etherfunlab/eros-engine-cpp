// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `SceneStateRepo` (`scene_state.rs`): where a persona instance is and what she last
// wore.

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>

namespace eros::store::repo::scene_state {

// `StoredPlace`: where she last was, and the whole seconds between that write and the reader's
// moment.
struct StoredPlace {
  std::string place;
  std::int64_t seconds_ago = 0;

  bool operator==(const StoredPlace&) const = default;
};

// `StoredOutfit`: the clothing slot of her last picture, who dressed her, the style of an
// accepted `ask_wear` or of an outfit kept into the water, and its age in whole seconds.
struct StoredOutfit {
  std::string clothing;
  std::optional<std::string> source;
  std::optional<std::string> wear;
  std::int64_t seconds_ago = 0;

  bool operator==(const StoredOutfit&) const = default;
};

// `SceneBefore`: each fact, or none where it is unwritten or stamped by this turn or a later one.
struct SceneBefore {
  std::optional<StoredPlace> place;
  std::optional<StoredOutfit> outfit;

  bool operator==(const SceneBefore&) const = default;
};

// `OutfitWrite`: the outfit columns of one write.
struct OutfitWrite {
  std::string clothing;
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::optional<std::string> source = {};
  std::optional<std::string> wear = {};
  // NOLINTEND(readability-redundant-member-init)
};

// `before`: the place and the outfit of `instance_id` as a turn at its moment reads them. The
// moment is the `sent_at` of `driving_message`, else `now`.
boost::asio::awaitable<std::expected<SceneBefore, Error>>
before(Pool pool, core::Uuid instance_id, std::optional<core::Uuid> driving_message,
       core::Timestamp now);

// `set_place_if_live`: writes the place while `live_session_id` is live, in one transaction that
// holds the session row (`session_archive::lock_live_session`). False when the session is not live
// or a later turn already holds the place.
boost::asio::awaitable<std::expected<bool, Error>>
set_place_if_live(Pool pool, core::Uuid live_session_id, core::Uuid instance_id, std::string place,
                  std::optional<core::Uuid> driving_message);

// `set_outfit_if_live`: `set_place_if_live` for the outfit, under the outfit's own turn stamp.
boost::asio::awaitable<std::expected<bool, Error>>
set_outfit_if_live(Pool pool, core::Uuid live_session_id, core::Uuid instance_id,
                   OutfitWrite outfit, std::optional<core::Uuid> driving_message);

// `upsert_place`: the guarded place write, for a caller's own transaction that has already checked
// the session is live. The stamp is the `sent_at` of `driving_message`, else the clock; false when
// the row holds a later stamp. The connection must outlive the returned operation.
boost::asio::awaitable<std::expected<bool, Error>>
upsert_place(Connection& connection, core::Uuid instance_id, std::string place,
             std::optional<core::Uuid> driving_message);

} // namespace eros::store::repo::scene_state
