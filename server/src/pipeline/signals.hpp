// SPDX-License-Identifier: MIT
#pragma once

// What every pipeline of upstream's `pipeline/mod.rs` shares: the conversation signals a decision
// reads, the audit of a billable generation, and how a model's JSON answer is read.

#include "eros/core/affinity.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/text.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::pipeline {

// How long a turn waits for an audit write.
inline constexpr std::chrono::seconds AUDIT_WRITE_TIMEOUT{2};

// The signals of a session over its text-channel user rows, those before `before` when set, so the
// turn's own row is neither counted nor read as a gap of zero. A failed read counts none.
boost::asio::awaitable<core::ConversationSignals>
compute_signals_for_session(store::Pool pool, core::Uuid session_id, core::Affinity affinity,
                            std::optional<core::Uuid> before);

// `GenerationRecord`: one billable generation as its caller knows it. `model` is the configured
// slug, `served_model` what the provider named.
struct GenerationRecord {
  std::string task;
  std::optional<core::Uuid> session_id;
  std::optional<std::string> generation_id;
  std::optional<std::string> model;
  std::optional<std::string> served_model;
  std::optional<core::Value> usage;
};

// Log one completed call and store its `engine.llm_generations` row, waiting at most two seconds.
// The generation id when its row is committed, which a child row may then reference; none without
// one, or when the write failed. Runs on a strand.
boost::asio::awaitable<std::optional<std::string>> record_generation(store::Pool pool,
                                                                     GenerationRecord rec);

// `find_json_block`: the text from the first `{` to the `}` that balances it, braces inside string
// literals left out of the count; none when nothing balances it. The view is into `raw`.
std::optional<std::string_view> find_json_block(std::string_view raw);
std::optional<std::string_view> find_json_block(core::StringTemporary auto&&) = delete;

// `parse_llm_json`: the `T` that `read` reads from a model's answer, which is JSON as a whole or
// holds a JSON object between fences or prose; none when neither reads.
template <class T>
std::optional<T> parse_llm_json(std::string_view raw, T (*read)(core::json::JsonReader&)) {
  if (auto whole = core::json::from_str(raw, read)) {
    return std::move(*whole);
  }
  if (const auto block = find_json_block(raw)) {
    if (auto inner = core::json::from_str(*block, read)) {
      return std::move(*inner);
    }
  }
  return std::nullopt;
}

} // namespace eros::server::pipeline
