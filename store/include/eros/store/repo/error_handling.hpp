// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `ErrorHandlingRepo` (`error_handling.rs`): the `engine.error_handling_config` table.

#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <string>

namespace eros::store::repo::error_handling {

// `pick_chat_stream_fallback_phrase`: one element of the
// `chat_stream_failure_fallback_phrases` payload, drawn uniformly at random; none when the row is
// missing, its payload is not a non-empty array, or the element drawn is not a string.
boost::asio::awaitable<std::expected<std::optional<std::string>, Error>>
pick_chat_stream_fallback_phrase(Pool pool);

} // namespace eros::store::repo::error_handling
