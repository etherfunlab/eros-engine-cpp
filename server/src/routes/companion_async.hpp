// SPDX-License-Identifier: MIT
#pragma once

// From upstream's `routes/companion_async.rs`: `QueuedTurnParams`, the per-turn knobs a send stores
// in `chat_turn_queue.params`. The async route itself is stage 5's.

#include "byok.hpp"
#include "routes/companion.hpp"
#include "routes/companion_stream.hpp"

#include "eros/core/json.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/uuid.hpp"

#include <optional>
#include <string>
#include <vector>

namespace eros::server::holiday {

// Upstream's `holiday::bounded_raw`: a raw locale value trimmed, none when absent, blank, or
// longer than 64 bytes.
std::optional<std::string> bounded_raw(const std::optional<std::string>& value);

} // namespace eros::server::holiday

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

} // namespace eros::server::routes
