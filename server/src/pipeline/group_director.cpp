// SPDX-License-Identifier: MIT
#include "pipeline/group_director.hpp"

#include "app_state.hpp"
#include "cancelled.hpp"
#include "log.hpp"
#include "pipeline/burst.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/reasoning_call.hpp"
#include "uuid_v4.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/group.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/text.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/decision.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <cstddef>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline {

namespace {

namespace asio = boost::asio;

// The verdict's schema without its handles: `member` and `with` get theirs from the turn.
constexpr std::string_view RESPONSE_FORMAT = R"({
  "type": "json_schema",
  "json_schema": {
    "name": "group_director",
    "strict": true,
    "schema": {
      "type": "object",
      "additionalProperties": false,
      "required": ["speakers", "reason"],
      "properties": {
        "speakers": {
          "type": "array",
          "items": {
            "type": "object",
            "additionalProperties": false,
            "required": ["member", "action", "inner_state", "reply_mode", "clothing", "with"],
            "properties": {
              "member": { "type": "string" },
              "action": { "type": "string",
                "enum": ["reply_text", "reply_image", "reply_text_image"] },
              "inner_state": { "type": ["string", "null"] },
              "reply_mode": { "type": ["string", "null"],
                "enum": ["listen", "follow", "ask", "judge", null] },
              "clothing": { "type": ["string", "null"] },
              "with": { "type": ["string", "null"] }
            }
          }
        },
        "reason": { "type": ["string", "null"] }
      }
    }
  }
})";

} // namespace

std::string director_context(std::optional<std::string_view> title,
                             std::span<const DirectorSeat> seats, bool image_available,
                             std::string_view transcript,
                             std::span<const std::string> mention_names, std::string_view latest) {
  std::string s;
  if (title) {
    s += std::format("[群聊] {}\n", *title);
  }
  s += "[成员]\n";
  std::string handles;
  for (std::size_t i = 0; i < seats.size(); ++i) {
    const DirectorSeat& seat = seats[i];
    const std::string_view personality = core::trim(seat.personality.value_or(""));
    const std::string who = personality.empty() ? std::format("{} ", seat.name)
                                                : std::format("{}（{}）", seat.name, personality);
    s += std::format("- {}：{}bond={} chemistry={} 亲密度=第 {} 档\n", core::handle(i), who,
                     core::as_key(seat.bond), core::as_key(seat.chemistry), seat.rung);
    handles += (i == 0 ? "" : "/") + core::handle(i);
  }
  s += std::format("[图片能力] 本轮可发图={}\n", image_available ? "是" : "否");
  if (image_available) {
    s += std::format(
        "[同框] 发图的发言人可用 with 指定一位同框成员（{}），独自一人或不发图时为 null\n",
        handles);
  }
  s += "[最近群聊]\n";
  s += core::trim(transcript).empty() ? "（无）" : transcript;
  s += '\n';
  if (!mention_names.empty()) {
    s += "[用户点名] ";
    for (std::size_t i = 0; i < mention_names.size(); ++i) {
      s += i == 0 ? "" : "、";
      s += mention_names[i];
    }
    s += '\n';
  }
  s += std::format("\n[用户最新消息]\n{}", latest);
  return s;
}

core::Value director_response_format(std::size_t seat_count) {
  core::Value handles = core::Value::array();
  for (std::size_t i = 0; i < seat_count; ++i) {
    handles.push_back(core::handle(i));
  }
  core::Value format = core::json::parse_value(RESPONSE_FORMAT).value();
  core::Value& entry =
      format["json_schema"]["schema"]["properties"]["speakers"]["items"]["properties"];
  entry["member"]["enum"] = handles;
  handles.push_back(nullptr);
  entry["with"]["enum"] = std::move(handles);
  return format;
}

asio::awaitable<DirectorRun> run_director(AppState state, core::Uuid group_session_id,
                                          llm::model_config::ResolvedGroupDirector director,
                                          std::string ctx, std::size_t seat_count,
                                          ReasoningSink on_reasoning) {
  std::vector<std::string> chain{std::move(director.model)};
  chain.insert(chain.end(), director.fallback_model.begin(), director.fallback_model.end());
  JudgeCall call{
      .task = std::string(DIRECTOR_TASK),
      .session_id = group_session_id,
      .chain = std::move(chain),
      .system = std::move(director.director_prompt),
      .user = std::move(ctx),
      .temperature = static_cast<float>(director.temperature),
      .max_tokens = director.max_tokens,
      .sampling = director.sampling,
      .response_format = std::nullopt,
      .open_cap = STREAM_OPEN_TIMEOUT,
      .attempt_budget = STREAM_OPEN_TIMEOUT + STREAM_TOTAL_TIMEOUT,
  };
  if (director.structured_output) {
    call.response_format = director_response_format(seat_count);
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await reasoning_call<core::DirectorVerdict>(
      std::move(state), std::move(call), core::parse_verdict, std::move(on_reasoning));
}

DirectorCast director_cast(const DirectorRun& run, std::size_t seat_count, bool image_available) {
  DirectorCast out{.cues = {}, .status = as_str(run.status)};
  if (run.verdict) {
    out.cues = core::normalize(*run.verdict, seat_count, image_available);
  }
  if (out.cues.empty()) {
    if (run.status == PdeStatus::Ok) {
      out.status = "empty";
    }
    out.cues = core::fallback_cues(seat_count);
  }
  return out;
}

std::optional<core::Value> director_audit_payload(const DirectorRun& run) {
  if (!run.verdict && !run.raw && run.reasoning.empty()) {
    return std::nullopt;
  }
  core::Value out =
      run.verdict ? core::Value(core::Json(*run.verdict)) : core::Value(core::Value::object());
  if (!run.verdict && run.raw) {
    out["raw"] = *run.raw;
  }
  out["reasoning"] = run.reasoning.empty() ? core::Value(nullptr) : core::Value(run.reasoning);
  return out;
}

asio::awaitable<void> record_director_event(store::Pool pool, core::Uuid user_id,
                                            core::Uuid group_session_id, core::Uuid user_message_id,
                                            std::string status, DirectorRun run,
                                            core::Value inputs) {
  const SplitFailures split = split_failures(run.failures);
  store::repo::decision::DecisionEventInsert event{
      .run_id = new_v4(),
      .user_id = user_id,
      .session_id = group_session_id,
      .message_id = user_message_id,
      .status = std::move(status),
      .payload = director_audit_payload(run),
      .inputs = std::move(inputs),
      .generation_id = std::move(run.generation_id),
      .llm_attempts = column_of(split.llm_attempts),
      .gateway_errors = column_of(split.gateway_errors),
  };
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto recorded = co_await store::repo::decision::record(std::move(pool), std::move(event));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!recorded) {
    log::warn(log::kTarget, std::format("group director: decision-event audit write failed: {}",
                                        store::to_string(recorded.error())));
  }
}

} // namespace eros::server::pipeline
