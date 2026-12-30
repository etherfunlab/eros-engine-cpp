// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `InsightEventRepo` (`insight.rs`): the audit rows of the human insight chain
// (`engine.human_insights_events`), one per model call.

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <string>

namespace eros::store::repo::insight {

// `InsightEventInsert`.
struct InsightEventInsert {
  core::Uuid run_id;
  core::Uuid user_id;
  std::optional<core::Uuid> session_id;
  std::optional<core::Uuid> message_id;
  std::string stage;
  std::string status;
  // `{"facts": [...]}` as the model emitted it (stage `facts`), the model's profile object (stage
  // `profile`), or none.
  std::optional<core::Value> payload;
  // What `record_generation` returned, never the response's own id.
  std::optional<std::string> generation_id;
};

// `record`: append one row.
boost::asio::awaitable<std::expected<void, Error>> record(Pool pool, InsightEventInsert ev);

} // namespace eros::store::repo::insight
