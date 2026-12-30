// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/companion_async.rs`: `POST /v2/comp/session/{session_id}/message/async`, which
// queues a turn for the worker of `pipeline/chat_queue.hpp`, and `QueuedTurnParams`, the per-turn
// knobs a send stores in `chat_turn_queue.params`.

#include "app_state.hpp"
#include "byok.hpp"
#include "http/router.hpp"
#include "routes/companion.hpp"
#include "routes/companion_stream.hpp"
#include "routes/user_gender.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/uuid.hpp"

#include <optional>
#include <string>
#include <vector>

namespace eros::server::routes {

// `QueuedTurnParams`: field for field the optional tail of `StreamSendRequest`.
struct QueuedTurnParams {
  std::optional<std::string> tier;
  std::optional<core::MemoryScope> memory_scope;
  std::optional<AffinityScopeDto> affinity_scope;
  std::optional<std::vector<PromptTraitDto>> prompt_traits;
  std::optional<LlmAuditDto> audit;
  std::optional<std::string> image_url;
  std::optional<ImageReplyParams> image;
  std::optional<core::Uuid> reply_to_message_id;
  std::optional<std::string> user_timezone;
  std::optional<std::string> user_country;
  std::optional<std::string> user_region;
  // Left out when none.
  std::optional<UserGender> user_gender;
  std::optional<UserActionDto> action;
  // Left out when none.
  std::optional<std::string> outfit;
  // Left out when none.
  std::optional<byok::QueuedByok> byok;

  bool operator==(const QueuedTurnParams&) const = default;
};

// `serde_json::to_value(params)`: every field but the three `skip_serializing_if` ones, a none as
// `null`. The value is an object, so the core writer writes its keys, and those of every object
// inside it, in byte order.
core::Value to_value(const QueuedTurnParams& params);

// Every field may be left out, and an unknown one is skipped.
QueuedTurnParams read_queued_turn_params(core::json::JsonReader& reader);

// The knobs of `req`, once it has passed its validation.
QueuedTurnParams queued_params(const StreamSendRequest& req);

// `companion_async::router()`, behind the authenticated tree's layers.
void companion_async(http::Router& router, const AppState& state);

} // namespace eros::server::routes
