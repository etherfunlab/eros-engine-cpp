// SPDX-License-Identifier: MIT
#include "pipeline/insights.hpp"

#include "app_state.hpp"
#include "log.hpp"
#include "pipeline/profile_rebuild.hpp"
#include "pipeline/signals.hpp"
#include "prompt/insight.hpp"
#include "prompt/prompt.hpp"
#include "uuid_v4.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/text.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/error.hpp"
#include "eros/store/repo/character_insight.hpp"
#include "eros/store/repo/human_fact.hpp"
#include "eros/store/repo/insight.hpp"
#include "eros/store/repo/lib.hpp"
#include "eros/store/repo/profile_state.hpp"
#include "eros/store/repo/user_insight.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline {

namespace {

namespace asio = boost::asio;
namespace character_insight = store::repo::character_insight;
namespace human_fact = store::repo::human_fact;
namespace profile_state = store::repo::profile_state;
namespace user_insight = store::repo::user_insight;
using core::Value;
using llm::model_config::ModelConfig;
using llm::openrouter::ChatRequest;
using log::kTarget;

constexpr std::string_view INSIGHT_TASK = "insight_extraction";

// `CallAudit`: what the audit row of an answered call says. A call without an answer has no row.
struct CallAudit {
  std::string status;
  std::optional<Value> payload;
  // What `record_generation` returned, never the response's own id.
  std::optional<std::string> generation_id;
};

// The facts an extraction call gave.
template <class Fact> struct Extracted {
  std::vector<Fact> facts;
  std::optional<CallAudit> audit;
};

// The object a structuring call gave, empty without one.
struct Structured {
  Value insights = Value::object();
  std::optional<CallAudit> audit;
};

struct Answer {
  std::string raw;
  std::optional<std::string> generation_id;
};

bool blank(std::string_view text) { return core::trim(text).empty(); }

std::optional<Value> read_json(std::string_view raw) {
  return parse_llm_json<Value>(raw, [](core::json::JsonReader& in) { return in.read_value(); });
}

// `Resolved` is a `ResolvedExtract` or a `ResolvedModel`.
template <class Resolved>
ChatRequest request_for(std::string_view task, const Resolved& resolved, const InsightTurn& turn) {
  ChatRequest request;
  request.model = resolved.model;
  request.fallback_model = resolved.fallback_model;
  request.temperature = static_cast<float>(resolved.temperature);
  request.max_tokens = resolved.max_tokens;
  request.sampling = resolved.sampling;
  request.user = turn.audit_user;
  request.task = task;
  return request;
}

ChatRequest extraction_request(std::string_view task,
                               const llm::model_config::ResolvedExtract& resolved,
                               const InsightTurn& turn) {
  ChatRequest request = request_for(task, resolved, turn);
  request.messages.push_back({.role = "system", .content = resolved.extract_prompt});
  request.messages.push_back(
      {.role = "user", .content = prompt::facts_user_message(turn.user_msg, turn.assistant_msg)});
  return request;
}

// The answer to `request`, its generation recorded. None when no model answered, logged under
// `what`.
asio::awaitable<std::optional<Answer>> ask(AppState state, ChatRequest request,
                                           core::Uuid session_id, std::string what) {
  std::string task = request.task.value_or("");
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto response = co_await state.openrouter->execute(std::move(request));
  if (!response) {
    log::warn(kTarget, std::format("{} LLM call failed: {}", what, to_string(response.error())));
    co_return std::nullopt;
  }
  auto generation_id =
      co_await record_generation(state.pool, GenerationRecord{
                                                 .task = std::move(task),
                                                 .session_id = session_id,
                                                 .generation_id = response->generation_id,
                                                 .model = response->model,
                                                 .served_model = response->model,
                                                 .usage = response->usage,
                                             });
  co_return Answer{
      .raw = std::string(core::trim(response->reply)),
      .generation_id = std::move(generation_id),
  };
}

// The array `key` of an answer; null for a missing one and for any other value.
const Value* array_of(const Value& answer, std::string_view key) {
  const Value* const found = core::detail::find_field(answer, key);
  return found != nullptr && found->is_array() ? found : nullptr;
}

// ─── The human chain ───────────────────────────────────────────────────────────────────────────

asio::awaitable<Extracted<human_fact::FactInput>> extract_facts(AppState state, InsightTurn turn) {
  Extracted<human_fact::FactInput> out;
  if (blank(turn.user_msg)) {
    co_return out;
  }
  const auto resolved = state.model_config->resolve_insight_extract();
  if (!resolved) {
    co_return out;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto answer = co_await ask(state, extraction_request(INSIGHT_TASK, *resolved, turn),
                             turn.session_id, "fact extraction");
  if (!answer) {
    co_return out;
  }
  const auto parsed = read_json(answer->raw);
  if (!parsed) {
    out.audit = CallAudit{.status = "parse_error",
                          .payload = std::nullopt,
                          .generation_id = std::move(answer->generation_id)};
    co_return out;
  }
  if (const Value* const items = array_of(*parsed, "facts")) {
    std::size_t ignored = 0;
    for (const Value& item : *items) {
      if (auto fact = human_fact::FactInput::from_json(item)) {
        out.facts.push_back(std::move(*fact));
      } else {
        ++ignored;
      }
    }
    // A prompt that still asks for plain strings makes every item land here.
    if (ignored > 0) {
      log::warn(kTarget,
                std::format("fact extraction: ignored fact items that are not objects with content "
                            "(a prompt still on the string-array contract yields only these) "
                            "ignored={}",
                            ignored));
    }
  }
  // The row keeps `facts` as the model wrote it.
  Value payload = Value::object();
  const Value* const emitted = core::detail::find_field(*parsed, "facts");
  payload["facts"] = emitted != nullptr ? *emitted : Value::array();
  out.audit = CallAudit{.status = out.facts.empty() ? "empty" : "ok",
                        .payload = std::move(payload),
                        .generation_id = std::move(answer->generation_id)};
  co_return out;
}

// `record_facts`: the facts into the ledger and onto the user's count of pending ones. The count,
// or none when a write failed or the user is erased. A failed ledger write leaves the count alone.
asio::awaitable<std::optional<std::int32_t>> record_facts(AppState state, core::Uuid user_id,
                                                          std::vector<human_fact::FactInput> facts,
                                                          human_fact::FactSource source) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto written =
      co_await human_fact::upsert_run(state.pool, user_id, std::move(facts), source);
  if (!written) {
    log::warn(kTarget, std::format("fact ledger write failed: {} user_id={}",
                                   store::to_string(written.error()), user_id.to_string()));
    co_return std::nullopt;
  }
  const auto pending =
      co_await profile_state::bump(state.pool, user_id, static_cast<std::int32_t>(*written));
  if (!pending) {
    log::warn(kTarget, std::format("profile rebuild counter bump failed: {} user_id={}",
                                   store::to_string(pending.error()), user_id.to_string()));
    co_return std::nullopt;
  }
  co_return *pending;
}

// ─── The character's and the user's chain ──────────────────────────────────────────────────────

// What the two chains of a relationship do not share.
struct CharacterChain {
  static constexpr std::string_view WHO = "character";
  static constexpr std::string_view EXTRACTION_TASK = "character_insight_extraction";
  static constexpr std::string_view STRUCTURING_TASK = "character_insight_structuring";
  static constexpr auto RESOLVE = &ModelConfig::resolve_character_insight_extract;
  static constexpr auto PROMPT = &prompt::extract_character_insights_prompt;
  static constexpr auto LOAD = &character_insight::load;
  static constexpr auto EXISTING = &character_insight::existing_as_extraction_json;
  static constexpr auto APPLY = &character_insight::apply_extraction_if_live;
  static constexpr auto RECORD = &character_insight::record;
  using Event = character_insight::CharacterInsightEventInsert;

  static bool idle(const InsightTurn& turn) { return blank(turn.assistant_msg); }

  // An answer that is JSON but no object is still searched for one.
  static std::optional<Value> read(std::string_view raw) {
    if (auto whole = core::json::parse_value(raw); whole && whole->is_object()) {
      return std::move(*whole);
    }
    if (const auto block = find_json_block(raw)) {
      if (auto inner = core::json::parse_value(*block); inner && inner->is_object()) {
        return std::move(*inner);
      }
    }
    return std::nullopt;
  }
};

struct UserChain {
  static constexpr std::string_view WHO = "user";
  static constexpr std::string_view EXTRACTION_TASK = "user_insight_extraction";
  static constexpr std::string_view STRUCTURING_TASK = "user_insight_structuring";
  static constexpr auto RESOLVE = &ModelConfig::resolve_user_insight_extract;
  static constexpr auto PROMPT = &prompt::extract_user_insights_prompt;
  static constexpr auto LOAD = &user_insight::load;
  static constexpr auto EXISTING = &user_insight::existing_as_extraction_json;
  static constexpr auto APPLY = &user_insight::apply_extraction_if_live;
  static constexpr auto RECORD = &user_insight::record;
  using Event = user_insight::UserInsightEventInsert;

  static bool idle(const InsightTurn& turn) {
    return blank(turn.user_msg) || blank(turn.assistant_msg);
  }

  // An answer that is JSON but no object is not searched for one.
  static std::optional<Value> read(std::string_view raw) {
    auto parsed = read_json(raw);
    if (parsed && !parsed->is_object()) {
      parsed.reset();
    }
    return parsed;
  }
};

// Stage 1: the facts as plain strings, with the model's `details` beside them in the audit row.
template <class Chain>
asio::awaitable<Extracted<std::string>> extract_strings(AppState state, InsightTurn turn) {
  Extracted<std::string> out;
  if (Chain::idle(turn)) {
    co_return out;
  }
  const auto resolved = (state.model_config.get()->*Chain::RESOLVE)();
  if (!resolved) {
    co_return out;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto answer = co_await ask(state, extraction_request(Chain::EXTRACTION_TASK, *resolved, turn),
                             turn.session_id, std::format("{} fact extraction", Chain::WHO));
  if (!answer) {
    co_return out;
  }
  const auto parsed = read_json(answer->raw);
  if (!parsed) {
    out.audit = CallAudit{.status = "parse_error",
                          .payload = store::repo::parse_error_payload(answer->raw),
                          .generation_id = std::move(answer->generation_id)};
    co_return out;
  }
  if (const Value* const items = array_of(*parsed, "facts")) {
    for (const Value& item : *items) {
      if (item.is_string()) {
        out.facts.push_back(item.get<std::string>());
      }
    }
  }
  Value payload = Value::object();
  payload["facts"] = out.facts;
  const Value* const details = array_of(*parsed, "details");
  payload["details"] = details != nullptr ? *details : Value::array();
  out.audit = CallAudit{.status = out.facts.empty() ? "empty" : "ok",
                        .payload = std::move(payload),
                        .generation_id = std::move(answer->generation_id)};
  co_return out;
}

// Stage 2: the facts as the fields of the profile, given what it holds already.
template <class Chain>
asio::awaitable<Structured> structure(AppState state, InsightTurn turn,
                                      std::vector<std::string> facts,
                                      std::optional<Value> existing) {
  ChatRequest request = request_for(
      Chain::STRUCTURING_TASK,
      state.model_config->resolve_structuring(Chain::STRUCTURING_TASK, Chain::EXTRACTION_TASK),
      turn);
  request.messages.push_back(
      {.role = "user", .content = Chain::PROMPT(facts, existing ? &*existing : nullptr)});
  Structured out;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto answer = co_await ask(state, std::move(request), turn.session_id,
                             std::format("{} structuring", Chain::WHO));
  if (!answer) {
    co_return out;
  }
  auto parsed = Chain::read(answer->raw);
  if (!parsed) {
    out.audit = CallAudit{.status = "parse_error",
                          .payload = store::repo::parse_error_payload(answer->raw),
                          .generation_id = std::move(answer->generation_id)};
    co_return out;
  }
  out.insights = std::move(*parsed);
  // Which fields were filled already tells a fact that was dropped from one that was covered.
  Value audited = out.insights;
  audited["_existing_keys"] = store::repo::existing_keys(existing);
  out.audit = CallAudit{.status = out.insights.empty() ? "empty" : "ok",
                        .payload = std::move(audited),
                        .generation_id = std::move(answer->generation_id)};
  co_return out;
}

// The audit row of one stage of a run.
template <class Chain>
asio::awaitable<void> write_event(AppState state, InsightTurn turn, core::Uuid run_id,
                                  core::Uuid instance_id, std::string stage, CallAudit audit) {
  typename Chain::Event event{
      .run_id = run_id,
      .instance_id = instance_id,
      .session_id = turn.session_id,
      .message_id = turn.message_id,
      .stage = stage,
      .status = std::move(audit.status),
      .payload = std::move(audit.payload),
      .generation_id = std::move(audit.generation_id),
  };
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto written = co_await Chain::RECORD(state.pool, std::move(event));
  if (!written) {
    log::warn(kTarget, std::format("{} insight event ({}) persist failed: {}", Chain::WHO, stage,
                                   store::to_string(written.error())));
  }
}

template <class Chain>
asio::awaitable<void> run_chain(AppState state, InsightTurn turn, core::Uuid live_session_id,
                                core::Uuid instance_id) {
  const core::Uuid run_id = new_v4();
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto extracted = co_await extract_strings<Chain>(state, turn);
  if (extracted.audit) {
    co_await write_event<Chain>(state, turn, run_id, instance_id, "extraction",
                                std::move(*extracted.audit));
  }
  if (extracted.facts.empty()) {
    co_return;
  }
  // Without the stored row the model would answer from this turn alone, and its answer would
  // replace what the profile has gathered. So a failed read ends the run; no row yet does not.
  const auto row = co_await Chain::LOAD(state.pool, instance_id);
  if (!row) {
    log::warn(kTarget, std::format("{}_insights load failed, skipping structuring: {}", Chain::WHO,
                                   store::to_string(row.error())));
    co_return;
  }
  std::optional<Value> existing;
  if (*row) {
    existing = Chain::EXISTING(**row);
  }
  auto structured =
      co_await structure<Chain>(state, turn, std::move(extracted.facts), std::move(existing));
  if (structured.audit) {
    co_await write_event<Chain>(state, turn, run_id, instance_id, "structuring",
                                std::move(*structured.audit));
  }
  if (structured.insights.empty()) {
    co_return;
  }
  // An archive during the calls leaves nothing to write to: the store checks the live session.
  const auto applied = co_await Chain::APPLY(state.pool, live_session_id, instance_id,
                                             std::move(structured.insights));
  if (!applied) {
    log::warn(kTarget, std::format("{}_insights apply failed: {}", Chain::WHO,
                                   store::to_string(applied.error())));
  }
}

} // namespace

asio::awaitable<void> extract_insights(AppState state, InsightTurn turn, core::Uuid user_id) {
  const core::Uuid run_id = new_v4();
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto extracted = co_await extract_facts(state, turn);
  if (extracted.audit) {
    store::repo::insight::InsightEventInsert event{
        .run_id = run_id,
        .user_id = user_id,
        .session_id = turn.session_id,
        .message_id = turn.message_id,
        .stage = "facts",
        .status = std::move(extracted.audit->status),
        .payload = std::move(extracted.audit->payload),
        .generation_id = std::move(extracted.audit->generation_id),
    };
    const auto written = co_await store::repo::insight::record(state.pool, std::move(event));
    if (!written) {
      log::warn(kTarget, std::format("insight event (facts) persist failed: {}",
                                     store::to_string(written.error())));
    }
  }
  if (extracted.facts.empty()) {
    co_return;
  }
  const human_fact::FactSource source{
      .session_id = turn.session_id,
      .message_id = turn.message_id,
      .run_id = run_id,
  };
  const auto pending = co_await record_facts(state, user_id, std::move(extracted.facts), source);
  if (!pending || *pending < profile_state::REBUILD_K) {
    co_return;
  }
  // The claim keeps overlapping turns and the sweeper from rebuilding one user twice.
  const auto token =
      co_await profile_state::claim(state.pool, user_id, state.config->profile_rebuild.claim_stale);
  if (!token) {
    log::warn(kTarget, std::format("profile rebuild claim failed: {} user_id={}",
                                   store::to_string(token.error()), user_id.to_string()));
    co_return;
  }
  if (*token) {
    co_await profile_rebuild::rebuild_user(state, user_id, **token);
  }
}

asio::awaitable<void> extract_character_insights(AppState state, InsightTurn turn,
                                                 core::Uuid live_session_id,
                                                 core::Uuid instance_id) {
  return run_chain<CharacterChain>(std::move(state), std::move(turn), live_session_id, instance_id);
}

asio::awaitable<void> extract_user_insights(AppState state, InsightTurn turn,
                                            core::Uuid live_session_id, core::Uuid instance_id) {
  return run_chain<UserChain>(std::move(state), std::move(turn), live_session_id, instance_id);
}

} // namespace eros::server::pipeline
