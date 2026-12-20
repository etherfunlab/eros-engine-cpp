// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `LlmGenerationRepo` (`generation.rs`): one `engine.llm_generations` row per billable
// generation.

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <string>

namespace eros::store::repo::generation {

// `LlmGenerationInsert`. `generation_id` is the provider's handle; `session_id` is none for a task
// with no conversation behind it. `served_model` is the model as the provider named it.
struct LlmGenerationInsert {
  std::string generation_id;
  std::optional<core::Uuid> session_id;
  std::string task;
  std::optional<std::string> model;
  std::optional<std::string> served_model;
  std::optional<core::Value> usage;
};

// `record`: idempotent by `generation_id`, the first write wins; `created_at` is the column's
// default.
boost::asio::awaitable<std::expected<void, Error>> record(Pool pool, LlmGenerationInsert g);

} // namespace eros::store::repo::generation
