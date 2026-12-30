// SPDX-License-Identifier: MIT
#include "pipeline/affinity_turn.hpp"

#include "app_state.hpp"
#include "dto.hpp"
#include "log.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/life_choice.hpp"
#include "pipeline/signals.hpp"
#include "prompt/prompt.hpp"
#include "rust_parse.hpp"
#include "timeout.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/affinity_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/events.hpp"

#include <boost/asio/awaitable.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::pipeline {

namespace {

namespace asio = boost::asio;
namespace affinity_repo = store::repo::affinity;
using core::ActionType;
using core::json::JsonReader;
using llm::openrouter::ChatRequest;
using log::kTarget;

constexpr std::string_view AFFINITY_TASK = "affinity_evaluation";
constexpr std::string_view SUMMARY_TASK = "affinity_summary";
// A shorter user turn is not evaluated.
constexpr std::size_t AFFINITY_EVAL_MIN_CHARS = 4;
constexpr std::chrono::seconds AFFINITY_SUMMARY_TIMEOUT{30};
// How many of the judge's reasons the summariser reads.
constexpr std::int64_t SUMMARY_REASONS_LIMIT = 5;

// `LlmAxisGrade`.
struct LlmAxisGrade {
  core::Value grade;
  std::optional<std::string> direction;
};

LlmAxisGrade read_axis_grade(JsonReader& reader) {
  constexpr auto FIELDS = std::to_array<std::string_view>({"grade", "direction"});
  constexpr std::array<bool, FIELDS.size()> DEFAULTS{true, true};
  LlmAxisGrade out;
  dto::read_struct(reader, "struct LlmAxisGrade", FIELDS, DEFAULTS, false, [&](std::size_t i) {
    if (i == 0) {
      out.grade = reader.read_value();
    } else {
      out.direction = dto::read_optional_string(reader);
    }
  });
  return out;
}

// `LlmAffinityEval`.
struct LlmAffinityEval {
  core::Value warmth;
  LlmAxisGrade trust;
  LlmAxisGrade intrigue;
  LlmAxisGrade intimacy;
  LlmAxisGrade tension;
  core::Value patience;
  std::string reason;
};

LlmAffinityEval read_affinity_eval(JsonReader& reader) {
  constexpr auto FIELDS = std::to_array<std::string_view>(
      {"warmth", "trust", "intrigue", "intimacy", "tension", "patience", "reason"});
  constexpr std::array<bool, FIELDS.size()> DEFAULTS{true, true, true, true, true, true, true};
  LlmAffinityEval out;
  dto::read_struct(reader, "struct LlmAffinityEval", FIELDS, DEFAULTS, false, [&](std::size_t i) {
    switch (i) {
    case 0:
      out.warmth = reader.read_value();
      break;
    case 1:
      out.trust = read_axis_grade(reader);
      break;
    case 2:
      out.intrigue = read_axis_grade(reader);
      break;
    case 3:
      out.intimacy = read_axis_grade(reader);
      break;
    case 4:
      out.tension = read_axis_grade(reader);
      break;
    case 5:
      out.patience = reader.read_value();
      break;
    default:
      out.reason = reader.read_string();
      break;
    }
  });
  return out;
}

// `LlmAffinitySummary`.
std::string read_summary(JsonReader& reader) {
  constexpr auto FIELDS = std::to_array<std::string_view>({"clause"});
  constexpr std::array<bool, FIELDS.size()> DEFAULTS{false};
  std::optional<std::string> clause;
  dto::read_struct(reader, "struct LlmAffinitySummary", FIELDS, DEFAULTS, false,
                   [&](std::size_t /*i*/) { clause = reader.read_string(); });
  if (!clause) {
    reader.missing_field("clause");
  }
  return *std::move(clause);
}

// A number, or a string that holds one, when it is an integer in `low..=high`.
std::optional<std::int8_t> bucket(const core::Value& value, double low, double high) {
  std::optional<double> n;
  if (value.is_number()) {
    n = value.get<double>();
  } else if (value.is_string()) {
    n = llm::detail::parse_f64(core::trim(value.get_ref<const std::string&>()));
  }
  if (!n || !std::isfinite(*n) || std::trunc(*n) != *n || *n < low || *n > high) {
    return std::nullopt;
  }
  return static_cast<std::int8_t>(*n);
}

// `fold_grade`: the signed grade; none for a malformed one.
std::optional<std::int8_t> fold_grade(const LlmAxisGrade& axis) {
  const std::optional<std::int8_t> n =
      axis.grade.is_null() ? std::optional<std::int8_t>{0} : bucket(axis.grade, 0.0, 4.0);
  if (!n) {
    return std::nullopt;
  }
  const std::string_view direction =
      axis.direction ? core::trim(*axis.direction) : std::string_view{"up"};
  if (direction == "up") {
    return n;
  }
  if (direction == "down") {
    return static_cast<std::int8_t>(-*n);
  }
  return std::nullopt;
}

// `fold_level`: whether the level is well formed; `out` is set unless it is omitted or null.
bool fold_level(const core::Value& value, std::optional<std::int16_t>& out) {
  if (value.is_null()) {
    return true;
  }
  out = bucket(value, 1.0, 3.0);
  return out.has_value();
}

// The request of a two-message judge call of `task`.
ChatRequest judge_request(const AppState& state, std::string_view task, std::string_view system,
                          std::string user, const std::optional<std::string>& audit_user) {
  llm::model_config::ResolvedModel resolved = state.model_config->resolve(task, std::nullopt);
  ChatRequest request;
  request.model = std::move(resolved.model);
  request.fallback_model = std::move(resolved.fallback_model);
  request.messages.push_back({.role = "system", .content = std::string(system)});
  request.messages.push_back({.role = "user", .content = std::move(user)});
  request.temperature = static_cast<float>(resolved.temperature);
  request.max_tokens = resolved.max_tokens;
  request.sampling = resolved.sampling;
  request.user = audit_user;
  request.task = task;
  return request;
}

GenerationRecord generation_of(std::string_view task, core::Uuid session_id,
                               const llm::openrouter::ChatResponse& response) {
  return {
      .task = std::string(task),
      .session_id = session_id,
      .generation_id = response.generation_id,
      .model = response.model,
      .served_model = response.model,
      .usage = response.usage,
  };
}

// `persist_affinity`: the turn's graded event, or its ghost. Whether the write carried the
// chemistry tier down; none when no graded event was committed.
asio::awaitable<std::optional<bool>> persist_affinity(AffinityTurn turn, AffinityEval eval,
                                                      core::Value context) {
  const store::Pool& pool = turn.state.pool;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto session = co_await store::repo::chat::get_session(pool, turn.session_id);
  double boost = 1.0;
  if (session && *session) {
    const auto demo = (*session)->metadata.find("is_demo");
    if (demo != (*session)->metadata.end() && demo->is_boolean() && demo->get<bool>()) {
      boost = turn.state.config->affinity_tuning.demo_boost;
    }
  }
  // The evaluator's call may have outlasted an archive of the session, which then gets no row.
  auto affinity = co_await affinity_repo::load_or_create_if_live(pool, turn.session_id,
                                                                 turn.user_id, turn.instance_id);
  if (!affinity) {
    log::warn(kTarget, std::format("affinity load_or_create failed: {}",
                                   store::to_string(affinity.error())));
    co_return std::nullopt;
  }
  if (!*affinity) {
    co_return std::nullopt;
  }

  std::string event_type = "message";
  switch (turn.action) {
  case ActionType::Ghost: {
    const auto counted =
        co_await affinity_repo::record_ghost(pool, **std::move(affinity), turn.user_message_id);
    if (!counted) {
      log::warn(kTarget,
                std::format("affinity record_ghost failed: {}", store::to_string(counted.error())));
    }
    co_return std::nullopt;
  }
  case ActionType::ProductQa:
    log::warn(kTarget, "persist_affinity called with ProductQa — ignoring");
    co_return std::nullopt;
  case ActionType::Proactive:
    event_type = "proactive";
    break;
  case ActionType::ReplyText:
  case ActionType::ReplyImage:
  case ActionType::ReplyTextImage:
    break;
  }
  const SplitFailures failures = split_failures(eval.failures);
  const double growth_scale = co_await life_choice::growth_scale_for(pool, turn.session_id);
  const auto persisted = co_await affinity_repo::persist_with_event(
      pool, **std::move(affinity), eval.verdict.grades, turn.rule_deltas, boost,
      turn.state.config->affinity_tuning, event_type, std::move(context), eval.generation_id,
      eval.verdict.levels, column_of(failures.llm_attempts), column_of(failures.gateway_errors),
      turn.user_message_id, turn.tier_drop, growth_scale, turn.journal_tz);
  if (!persisted) {
    log::warn(kTarget, std::format("affinity persist_with_event failed: {}",
                                   store::to_string(persisted.error())));
    co_return std::nullopt;
  }
  co_return persisted->chem_fell;
}

// `summarize_feeling`: rewrites the session's feeling clause from the row as the turn left it. Any
// failure keeps the old one.
asio::awaitable<void> summarize_feeling(AppState state, core::Uuid session_id,
                                        std::string persona_name, core::AffinityScope scope,
                                        std::optional<std::string> audit_user) {
  if (persona_name.empty()) {
    co_return;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto affinity = co_await affinity_repo::load(state.pool, session_id);
  if (!affinity || !*affinity) {
    co_return;
  }
  const auto reasons =
      co_await affinity_repo::recent_reasons(state.pool, session_id, SUMMARY_REASONS_LIMIT);
  std::string payload = prompt::affinity_summary_user_payload(
      persona_name, **affinity, scope, reasons.value_or(std::vector<std::string>{}));
  ChatRequest request = judge_request(state, SUMMARY_TASK, prompt::affinity_summary_system_prompt(),
                                      std::move(payload), audit_user);
  const auto response =
      co_await timeout(AFFINITY_SUMMARY_TIMEOUT, state.openrouter->execute(std::move(request)));
  if (!response) {
    log::warn(kTarget, std::format("affinity summary timed out after {}s; keeping old clause",
                                   AFFINITY_SUMMARY_TIMEOUT.count()));
    co_return;
  }
  if (!*response) {
    log::warn(kTarget,
              std::format("affinity summary LLM call failed: {}", to_string(response->error())));
    co_return;
  }
  co_await record_generation(state.pool, generation_of(SUMMARY_TASK, session_id, **response));
  const std::optional<std::string> clause = parse_affinity_summary((*response)->reply);
  if (!clause) {
    log::warn(kTarget, "affinity summary output unparseable; keeping old clause");
    co_return;
  }
  const auto written = co_await affinity_repo::set_feeling_clause(state.pool, session_id, *clause,
                                                                  (*affinity)->updated_at);
  if (!written) {
    log::warn(kTarget,
              std::format("feeling_clause write failed: {}", store::to_string(written.error())));
  }
}

} // namespace

AffinityVerdict parse_affinity_eval(std::string_view raw) {
  const auto parsed = parse_llm_json(raw, read_affinity_eval);
  if (!parsed) {
    return {};
  }
  const auto trust = fold_grade(parsed->trust);
  const auto intrigue = fold_grade(parsed->intrigue);
  const auto intimacy = fold_grade(parsed->intimacy);
  const auto tension = fold_grade(parsed->tension);
  core::EndpointLevelReads levels;
  if (!trust || !intrigue || !intimacy || !tension || !fold_level(parsed->warmth, levels.warmth) ||
      !fold_level(parsed->patience, levels.patience)) {
    return {};
  }
  return {
      .grades =
          {
              .trust = *trust,
              .intrigue = *intrigue,
              .intimacy = *intimacy,
              .tension = *tension,
          },
      .levels = levels,
      .reason = parsed->reason,
  };
}

std::optional<std::string> parse_affinity_summary(std::string_view raw) {
  const auto parsed = parse_llm_json(raw, read_summary);
  if (!parsed) {
    return std::nullopt;
  }
  const std::string_view clause = core::trim(*parsed);
  return clause.empty() ? std::nullopt : std::optional{std::string(clause)};
}

std::string affinity_eval_text(ActionType action, std::string_view assistant_msg,
                               const std::optional<std::string>& image_caption) {
  if (!core::trim(assistant_msg).empty()) {
    return std::string(assistant_msg);
  }
  if (action == ActionType::ReplyImage || action == ActionType::ReplyTextImage) {
    const std::string_view caption =
        image_caption ? core::trim(*image_caption) : std::string_view{};
    return std::string(caption.empty() ? std::string_view{"[发送了一张照片]"} : caption);
  }
  return {};
}

std::optional<std::string_view> eval_skip_reason(ActionType action, std::size_t user_msg_chars,
                                                 bool assistant_empty, bool action_turn) {
  switch (action) {
  case ActionType::Proactive:
    return "proactive";
  case ActionType::Ghost:
    return "ghost";
  case ActionType::ProductQa:
    return "product_qa";
  case ActionType::ReplyText:
  case ActionType::ReplyImage:
  case ActionType::ReplyTextImage:
    break;
  }
  if (user_msg_chars < AFFINITY_EVAL_MIN_CHARS && !action_turn) {
    return "short_user_msg";
  }
  if (assistant_empty) {
    return "empty_assistant";
  }
  return std::nullopt;
}

core::Value build_affinity_context(std::string_view reason,
                                   std::optional<std::string_view> skip_reason) {
  core::Value out = core::Value::object();
  if (!reason.empty()) {
    out["affinity_reason"] = reason;
  }
  if (skip_reason) {
    out["eval_skip_reason"] = *skip_reason;
  }
  return out;
}

bool movement_turn(const core::AxisGrades& grades, const core::EndpointLevelReads& levels) {
  return grades != core::AxisGrades{} || levels.warmth.value_or(2) != 2 ||
         levels.patience.value_or(2) != 2;
}

asio::awaitable<AffinityEval> evaluate_affinity(AppState state, core::Uuid session_id,
                                                std::string persona_name, core::Affinity affinity,
                                                std::string user_msg, std::string assistant_msg,
                                                std::optional<std::string> audit_user,
                                                std::chrono::seconds limit) {
  ChatRequest request = judge_request(
      state, AFFINITY_TASK, prompt::affinity_eval_system_prompt(),
      prompt::affinity_eval_user_payload(persona_name, affinity, user_msg, assistant_msg),
      audit_user);
  const std::string model = request.model;
  AffinityEval out;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto response = co_await timeout(limit, state.openrouter->execute(std::move(request)));
  if (!response) {
    log::warn(kTarget, std::format("affinity eval timed out after {}s; using rule-only deltas",
                                   limit.count()));
    out.failures.push_back({
        .value =
            llm::failure::GatewayError{
                .task = std::string(AFFINITY_TASK),
                .model = model,
                .kind = llm::failure::GatewayKind::TotalTimeout,
                .message = std::format("affinity eval timeout after {}s", limit.count()),
            },
    });
    co_return out;
  }
  if (!*response) {
    const llm::LlmError& error = response->error();
    log::warn(kTarget, std::format("affinity eval LLM call failed: {}", to_string(error)));
    // The whole chain was handed over, so an exhausted one carries every hop.
    const auto* const chain = std::get_if<llm::LlmError::Chain>(&error.value);
    if (chain != nullptr && !chain->failures.empty()) {
      out.failures = chain->failures;
    } else {
      out.failures.push_back(
          llm::failure::AttemptFailure::from_llm_error(AFFINITY_TASK, model, error));
    }
    co_return out;
  }
  out.generation_id =
      co_await record_generation(state.pool, generation_of(AFFINITY_TASK, session_id, **response));
  out.failures = (*response)->failures;
  out.verdict = parse_affinity_eval((*response)->reply);
  log::debug(kTarget, std::format("affinity eval parsed affinity_reason={}", out.verdict.reason));
  if (!out.generation_id) {
    out.skip_reason = "eval_no_generation_id";
  }
  co_return out;
}

asio::awaitable<void> run_affinity_turn(AffinityTurn turn) {
  AffinityEval eval;
  // The feeling clause gets the name only on a turn whose evaluation was due.
  std::string persona_name;
  if (turn.activity_turn) {
    eval.skip_reason = "activity";
    turn.rule_deltas = {};
  } else {
    eval.skip_reason = eval_skip_reason(turn.action, core::char_count(turn.user_msg),
                                        core::trim(turn.eval_text).empty(), turn.action_turn);
  }
  if (!eval.skip_reason) {
    persona_name = turn.persona.genome.name;
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto current = co_await affinity_repo::load(turn.state.pool, turn.session_id);
    if (current && *current && !persona_name.empty()) {
      eval = co_await evaluate_affinity(turn.state, turn.session_id, persona_name, **current,
                                        turn.user_msg, turn.eval_text, turn.client_id);
    } else {
      eval.skip_reason = "no_persona_or_affinity";
    }
  }

  core::Value context = build_affinity_context(eval.verdict.reason, eval.skip_reason);
  const bool judged = !eval.skip_reason && eval.generation_id;
  const std::optional<bool> committed = co_await persist_affinity(turn, eval, std::move(context));

  // A turn that carried chemistry down a tier ends an intimate event of hers under way since
  // before its message, in a write of its own after the affinity's.
  if (committed.value_or(false) && turn.user_message_id && !turn.activity_turn) {
    const auto ended = co_await store::repo::events::end_intimate_after_message(
        turn.state.pool, turn.instance_id, *turn.user_message_id, core::utc_now());
    if (!ended) {
      log::warn(kTarget, std::format("ending an intimate event failed: {} session_id={}",
                                     store::to_string(ended.error()), turn.session_id.to_string()));
    }
  }

  if ((movement_turn(eval.verdict.grades, eval.verdict.levels) || !turn.tier_drop.empty()) &&
      turn.affinity_scope.active_count() > 0 &&
      turn.state.model_config->tasks.contains(std::string(SUMMARY_TASK))) {
    co_await summarize_feeling(turn.state, turn.session_id, persona_name, turn.affinity_scope,
                               turn.client_id);
  }

  // Last, so that an ask never delays the feeling clause.
  if (committed && judged) {
    co_await life_choice::maybe_ask(turn.state, turn.session_id, turn.user_id, turn.instance_id,
                                    turn.persona);
  }
}

asio::awaitable<std::expected<void, store::Error>> reset_ghost_streak(store::Pool pool,
                                                                      core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  const auto done =
      co_await store::query("UPDATE engine.companion_affinity SET ghost_streak = 0, updated_at = "
                            "now() WHERE session_id = $1 AND ghost_streak <> 0")
          .bind(session_id)
          .execute(**connection);
  if (!done) {
    co_return std::unexpected(done.error());
  }
  co_return std::expected<void, store::Error>{};
}

} // namespace eros::server::pipeline
