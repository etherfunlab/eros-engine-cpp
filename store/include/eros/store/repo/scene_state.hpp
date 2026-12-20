// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `SceneStateRepo` (`scene_state.rs`): where a persona instance is and what she last
// wore.

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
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

// `before`: the place and the outfit of `instance_id` as a turn at its moment reads them. The
// moment is the `sent_at` of `driving_message`, else `now`.
boost::asio::awaitable<std::expected<SceneBefore, Error>>
before(Pool pool, core::Uuid instance_id, std::optional<core::Uuid> driving_message,
       core::Timestamp now);

} // namespace eros::store::repo::scene_state
