// SPDX-License-Identifier: MIT
#include "pipeline/signals.hpp"

#include "log.hpp"
#include "timeout.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/debug_str.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/generation.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace eros::server::pipeline {

namespace {

namespace asio = boost::asio;

// How long a turn waits for an audit write.
constexpr std::chrono::seconds AUDIT_WRITE_TIMEOUT{2};

double hours_since(core::Timestamp at) {
  return static_cast<double>((core::utc_now() - at).num_minutes()) / 60.0;
}

// Rust's `{:?}` of an `Option` whose value reads `text`.
std::string some(const std::optional<std::string>& text) {
  return text ? std::format("Some({})", *text) : "None";
}

std::string some_str(const std::optional<std::string>& text) {
  return some(text ? std::optional{core::json::debug_str(*text)} : std::nullopt);
}

// A token count of the opaque `usage`, when it is an unsigned integer.
std::optional<std::string> count_of(const std::optional<core::Value>& usage, std::string_view key) {
  if (!usage || !usage->contains(key) || !usage->at(key).is_number_unsigned()) {
    return std::nullopt;
  }
  return std::to_string(usage->at(key).get<std::uint64_t>());
}

std::optional<std::string> cost_of(const std::optional<core::Value>& usage) {
  if (!usage || !usage->contains("cost") || !usage->at("cost").is_number()) {
    return std::nullopt;
  }
  return core::json::value_text(core::Value(usage->at("cost").get<double>()));
}

} // namespace

asio::awaitable<core::ConversationSignals>
compute_signals_for_session(store::Pool pool, core::Uuid session_id, core::Affinity affinity,
                            std::optional<core::Uuid> before) {
  using Counted = std::tuple<std::int64_t, std::optional<core::Timestamp>>;
  Counted counted;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (connection) {
    auto row = co_await store::query_as<Counted>(
                   "SELECT COUNT(*), MAX(c.sent_at) FROM engine.chat_messages c WHERE "
                   "c.session_id = $1 AND c.role = 'user' AND c.channel IS NULL AND ($2::uuid IS "
                   "NULL OR (c.sent_at, c.id) < (SELECT a.sent_at, a.id FROM engine.chat_messages "
                   "a WHERE a.id = $2))")
                   .bind(session_id)
                   .bind(before)
                   .fetch_one(**connection);
    if (row) {
      counted = *row;
    }
  }
  const auto& [message_count, last_time] = counted;
  const double since_message = last_time ? hours_since(*last_time) : 0.0;
  const std::optional<double> since_ghost =
      affinity.last_ghost_at ? std::optional{hours_since(*affinity.last_ghost_at)} : std::nullopt;
  co_return core::ConversationSignals{
      .message_count = message_count,
      .hours_since_last_message = since_message,
      .ghost_streak = affinity.ghost_streak,
      .hours_since_last_ghost = since_ghost,
  };
}

asio::awaitable<std::optional<std::string>> record_generation(store::Pool pool,
                                                              GenerationRecord rec) {
  const std::optional<std::string> session =
      rec.session_id ? std::optional{rec.session_id->to_string()} : std::nullopt;
  log::info(log::kTarget,
            std::format("openrouter: call completed task={} session={} generation_id={} model={} "
                        "served_model={} prompt_tokens={} completion_tokens={} total_tokens={} "
                        "cost={}",
                        core::json::debug_str(rec.task), some(session), some_str(rec.generation_id),
                        some_str(rec.model), some_str(rec.served_model),
                        some(count_of(rec.usage, "prompt_tokens")),
                        some(count_of(rec.usage, "completion_tokens")),
                        some(count_of(rec.usage, "total_tokens")), some(cost_of(rec.usage))));
  if (!rec.generation_id) {
    co_return std::nullopt;
  }
  const std::string id = *rec.generation_id;
  const std::string fields = std::format(
      "task={} generation_id={}", core::json::debug_str(rec.task), core::json::debug_str(id));
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto written =
      co_await timeout(AUDIT_WRITE_TIMEOUT,
                       store::repo::generation::record(pool, {
                                                                 .generation_id = id,
                                                                 .session_id = rec.session_id,
                                                                 .task = rec.task,
                                                                 .model = rec.model,
                                                                 .served_model = rec.served_model,
                                                                 .usage = rec.usage,
                                                             }));
  if (!written) {
    log::warn(log::kTarget, std::format("llm_generations: audit write timed out; child row will "
                                        "store NULL {} timeout_ms=2000",
                                        fields));
    co_return std::nullopt;
  }
  if (!*written) {
    log::warn(log::kTarget, std::format("llm_generations: audit write failed; child row will store "
                                        "NULL {} error={}",
                                        fields, to_string(written->error())));
    co_return std::nullopt;
  }
  co_return id;
}

std::optional<std::string_view> find_json_block(std::string_view raw) {
  const std::size_t start = raw.find('{');
  if (start == std::string_view::npos) {
    return std::nullopt;
  }
  int depth = 0;
  bool in_string = false;
  bool escape = false;
  for (std::size_t i = start; i < raw.size(); ++i) {
    const char c = raw[i];
    if (in_string) {
      if (escape) {
        escape = false;
      } else if (c == '\\') {
        escape = true;
      } else if (c == '"') {
        in_string = false;
      }
    } else if (c == '"') {
      in_string = true;
    } else if (c == '{') {
      ++depth;
    } else if (c == '}') {
      --depth;
      if (depth == 0) {
        return raw.substr(start, i - start + 1);
      }
    }
  }
  return std::nullopt;
}

} // namespace eros::server::pipeline
