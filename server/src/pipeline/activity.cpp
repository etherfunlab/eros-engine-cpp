// SPDX-License-Identifier: MIT
#include "pipeline/activity.hpp"

#include "app_state.hpp"
#include "byoc.hpp"
#include "cancelled.hpp"
#include "error.hpp"
#include "log.hpp"
#include "pipeline/affinity_turn.hpp"
#include "pipeline/dreaming/parse.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/life_choice.hpp"
#include "pipeline/notify.hpp"
#include "pipeline/signals.hpp"
#include "prompt/action.hpp"
#include "prompt/judge.hpp"
#include "prompt/prompt.hpp"
#include "task.hpp"
#include "timeout.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/activity.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/episode.hpp"
#include "eros/store/repo/journal.hpp"
#include "eros/store/repo/life_choices.hpp"
#include "eros/store/repo/persona.hpp"
#include "eros/store/repo/scan_state.hpp"
#include "eros/store/repo/session_archive.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::pipeline::activity {

namespace {

namespace asio = boost::asio;
namespace repo = store::repo::activity;
namespace affinity_repo = store::repo::affinity;
namespace chat = store::repo::chat;
namespace episode = store::repo::episode;
namespace journal = store::repo::journal;
using core::json::JsonReader;
using llm::model_config::ACTIVITY_JUDGE_TASK;

constexpr std::string_view kTarget = "eros_engine_cpp::pipeline::activity";

template <class T> using Checked = asio::awaitable<std::expected<T, AppError>>;

// The `?` of a repository call.
template <class T> std::expected<T, AppError> lift(std::expected<T, store::Error> read) {
  return std::move(read).transform_error(AppError::sqlx);
}

AppError conflict(std::string_view code, std::string message, std::string user_message) {
  return AppError::stream_pre({
      .status = 409,
      .code = code,
      .message = std::move(message),
      .user_message = std::move(user_message),
      .original_user_message_id = std::nullopt,
  });
}

AppError in_progress() {
  return conflict("activity_in_progress", "a date of this persona is in progress",
                  "你们正在约会中");
}

AppError choice_pending() {
  return conflict("choice_pending", "a life choice of this persona awaits an answer",
                  "对方还在等你回答之前的事");
}

AppError settling() {
  return conflict("activity_settling", "another request is settling this date",
                  "约会正在收尾，请稍后再试");
}

// `v.get(key).and_then(Value::as_str)`; null for anything but a string.
const std::string* text_of(const core::Value& value, std::string_view key) {
  const core::Value* const field = core::detail::find_field(value, key);
  return field != nullptr && field->is_string() ? &field->get_ref<const std::string&>() : nullptr;
}

std::optional<DateMoment> date_moment(const core::Value& item) {
  const std::string* const kind_text = text_of(item, "kind");
  const std::string* const summary_text = text_of(item, "summary");
  if (kind_text == nullptr || summary_text == nullptr) {
    return std::nullopt;
  }
  // An accepted give is journaled at its turn.
  const std::string_view kind = core::trim(*kind_text);
  if (kind == "gift" || std::ranges::find(dreaming::LLM_KINDS, kind) == dreaming::LLM_KINDS.end()) {
    return std::nullopt;
  }
  std::string summary = episode::one_line(*summary_text);
  if (summary.empty() || core::char_count(summary) > journal::JOURNAL_SUMMARY_MAX_CHARS) {
    return std::nullopt;
  }
  std::optional<core::NaiveDate> due_on;
  if (kind == "promise" || kind == "shared_plan") {
    if (const std::string* const due = text_of(item, "due_on")) {
      due_on = dreaming::parse_date(*due);
    }
  }
  return DateMoment{.kind = std::string(kind), .summary = std::move(summary), .due_on = due_on};
}

// The parent's affinity as it stands, decayed and refreshed the way every snapshot is read.
Checked<std::optional<core::Affinity>> current_affinity(AppState state, core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto affinity = lift(co_await affinity_repo::load(state.pool, session_id));
  if (affinity && *affinity) {
    (*affinity)->apply_time_decay();
    (*affinity)->refresh_endpoints(state.config->affinity_tuning);
  }
  co_return affinity;
}

// A settled date's stored result: the activity as stored, the affinity as it stands, and what its
// event committed.
Checked<Settlement> stored_result(AppState state, repo::ActivityRecord activity) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto deltas = lift(
      co_await affinity_repo::activity_event_deltas(state.pool, activity.session_id, activity.id));
  if (!deltas) {
    co_return std::unexpected(std::move(deltas.error()));
  }
  auto affinity = co_await current_affinity(state, activity.session_id);
  if (!affinity) {
    co_return std::unexpected(std::move(affinity.error()));
  }
  co_return Settlement{
      .activity = std::move(activity),
      .affinity = std::move(*affinity),
      .deltas = std::move(*deltas),
  };
}

asio::awaitable<std::expected<void, store::Error>> mark_settled(store::Pool pool, core::Uuid id,
                                                                core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto begun = co_await store::begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto marked = co_await repo::mark_settled_in_tx(**connection, id, now);
  if (!marked) {
    co_return std::unexpected(std::move(marked.error()));
  }
  co_return co_await store::commit(**connection);
}

// Mark the date settled with nothing else written.
Checked<Settlement> settle_quietly(AppState state, repo::ActivityRecord activity,
                                   core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto marked = co_await mark_settled(state.pool, activity.id, now);
  if (!marked) {
    co_return std::unexpected(AppError::sqlx(marked.error()));
  }
  activity.settled_at = now;
  auto affinity = co_await current_affinity(state, activity.session_id);
  if (!affinity) {
    co_return std::unexpected(std::move(affinity.error()));
  }
  co_return Settlement{
      .activity = std::move(activity),
      .affinity = std::move(*affinity),
      .deltas = std::nullopt,
  };
}

// The invitation as her action line states it, and her answer.
struct Opening {
  std::string invitation;
  std::string reply;
};

// `invitation_and_reply`: her answer is the assistant rows replying to the invitation, in order,
// one per line. Both are empty once the invitation row is gone. A date takes no `fkk`, so it reads
// plain.
Checked<Opening> invitation_and_reply(store::Pool pool, core::Uuid session_id,
                                      std::optional<core::Uuid> message_id) {
  Opening out;
  if (!message_id) {
    co_return out;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto row = lift(co_await chat::message_by_id_in_session(pool, session_id, *message_id));
  if (!row) {
    co_return std::unexpected(row.error());
  }
  if (*row) {
    const auto& metadata = (*row)->metadata;
    if (const auto action = prompt::action_from_metadata(metadata ? &*metadata : nullptr)) {
      out.invitation = prompt::action_subject(*action, std::nullopt);
    }
  }
  const auto chain = lift(co_await chat::replay_chain(pool, *message_id));
  if (!chain) {
    co_return std::unexpected(chain.error());
  }
  bool first = true;
  for (const chat::ReplayMessage& answer : *chain) {
    if (core::trim(answer.msg.content).empty()) {
      continue;
    }
    if (!std::exchange(first, false)) {
      out.reply += '\n';
    }
    out.reply += answer.msg.content;
  }
  co_return out;
}

// The date's rows as the judge reads them, one line each: 「对方：」 with any action marker for the
// user, her name for her. A row with nothing to read is left out. A stored `fkk` is worded for the
// default scope: a settlement has no request's scope in hand.
std::string render_transcript(const std::vector<chat::ChatMessage>& rows,
                              std::string_view persona_name) {
  const bool compatible = core::romance_compatible(core::AffinityScope());
  std::string out;
  for (const chat::ChatMessage& row : rows) {
    std::string text;
    std::string_view speaker = persona_name;
    if (row.role == "user") {
      speaker = "对方";
      text = prompt::transcript_user_text(row.metadata ? &*row.metadata : nullptr, row.content,
                                          compatible);
    } else if (row.role == "assistant") {
      text = row.content;
    } else {
      continue;
    }
    text = episode::one_line(text);
    if (text.empty()) {
      continue;
    }
    if (!out.empty()) {
      out += '\n';
    }
    out += std::format("{}：{}", speaker, text);
  }
  return out;
}

// The date's episode, from the sub-session's first row to its last. The transcript holds the last;
// the first is read on its own when the transcript left rows out. None with no rows.
Checked<std::optional<episode::EpisodeInsert>>
episode_row(store::Pool pool, core::Uuid instance_id, core::Uuid sub_session_id,
            std::vector<chat::ChatMessage> rows, std::int64_t omitted, std::string summary,
            std::optional<std::string> generation_id) {
  if (rows.empty()) {
    co_return std::nullopt;
  }
  episode::EpisodeInsert out{
      .instance_id = instance_id,
      .summary = std::move(summary),
      .started_at = rows.front().sent_at,
      .ended_at = rows.back().sent_at,
      .first_message_id = rows.front().id,
      .last_message_id = rows.back().id,
      .generation_id = std::move(generation_id),
  };
  if (omitted > 0) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto older =
        lift(co_await chat::history_slim_before(pool, sub_session_id, rows.front().id, omitted));
    if (!older) {
      co_return std::unexpected(older.error());
    }
    if (*older && !(*older)->empty()) {
      out.started_at = (*older)->front().sent_at;
      out.first_message_id = (*older)->front().id;
    }
  }
  co_return out;
}

// What one call of the judge hands back. `failures` holds every failed hop, also when a later one
// answered.
struct Judged {
  DateVerdict verdict;
  std::optional<std::string> generation_id;
  std::vector<llm::failure::AttemptFailure> failures;
};

// One call of the activity judge, its whole `[model] + fallback` chain handed over. A failed or
// timed-out call is the default verdict: nothing moves.
asio::awaitable<Judged> judge(AppState state, core::Uuid session_id, std::string payload) {
  llm::model_config::ResolvedModel resolved = state.model_config->resolve_activity_judge();
  const std::string model = resolved.model;
  llm::openrouter::ChatRequest request;
  request.model = std::move(resolved.model);
  request.fallback_model = std::move(resolved.fallback_model);
  request.messages.push_back(
      {.role = "system", .content = std::string(prompt::activity_judge_system_prompt())});
  request.messages.push_back({.role = "user", .content = std::move(payload)});
  request.temperature = static_cast<float>(resolved.temperature);
  request.max_tokens = resolved.max_tokens;
  request.sampling = resolved.sampling;
  request.task = ACTIVITY_JUDGE_TASK;

  Judged out;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto response =
      co_await timeout(ACTIVITY_JUDGE_TIMEOUT, state.openrouter->execute(std::move(request)));
  if (!response) {
    log::warn(kTarget, std::format("activity judge timed out after {}s session_id={}",
                                   ACTIVITY_JUDGE_TIMEOUT.count(), session_id.to_string()));
    out.failures.push_back({
        .value =
            llm::failure::GatewayError{
                .task = std::string(ACTIVITY_JUDGE_TASK),
                .model = model,
                .kind = llm::failure::GatewayKind::TotalTimeout,
                .message =
                    std::format("activity judge timeout after {}s", ACTIVITY_JUDGE_TIMEOUT.count()),
            },
    });
    co_return out;
  }
  if (!*response) {
    const llm::LlmError& error = response->error();
    log::warn(kTarget, std::format("activity judge call failed: {} session_id={}", to_string(error),
                                   session_id.to_string()));
    const auto* const chain = std::get_if<llm::LlmError::Chain>(&error.value);
    if (chain != nullptr && !chain->failures.empty()) {
      out.failures = chain->failures;
    } else {
      out.failures.push_back(
          llm::failure::AttemptFailure::from_llm_error(ACTIVITY_JUDGE_TASK, model, error));
    }
    co_return out;
  }
  const llm::openrouter::ChatResponse& answer = **response;
  out.generation_id =
      co_await record_generation(state.pool, GenerationRecord{
                                                 .task = std::string(ACTIVITY_JUDGE_TASK),
                                                 .session_id = session_id,
                                                 .generation_id = answer.generation_id,
                                                 .model = answer.model,
                                                 .served_model = answer.model,
                                                 .usage = answer.usage,
                                             });
  out.verdict = parse_date_verdict(answer.reply);
  out.failures = answer.failures;
  co_return out;
}

using Moved = std::optional<std::pair<core::Affinity, affinity_repo::EventDeltas>>;

// What a judged date's one transaction writes.
struct Writes {
  affinity_repo::ActivityVerdict verdict;
  std::optional<episode::EpisodeInsert> episode;
  std::vector<journal::JournalInsert> journal;
};

// The settlement's one transaction. It locks the activity's row first: a caller whose stale claim
// was taken over and settled meanwhile finds the stamp there, writes nothing, and gets none. An
// archive or an erasure that landed while the judge ran is found under the parent's row lock, and
// the date is then marked settled with nothing else.
asio::awaitable<std::expected<std::optional<Moved>, store::Error>>
write_settlement(store::Pool pool, core::Uuid session_id, Writes writes,
                 core::AffinityTuning tuning, core::Timestamp now) {
  const core::Uuid activity_id = writes.verdict.activity_id;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto begun = co_await store::begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  const auto stamped = co_await store::query_scalar<std::optional<core::Timestamp>>(
                           "SELECT settled_at FROM engine.activities WHERE id = $1 FOR UPDATE")
                           .bind(activity_id)
                           .fetch_one(**connection);
  if (!stamped) {
    co_return std::unexpected(stamped.error());
  }
  if (*stamped) {
    auto rolled_back = co_await store::rollback(**connection);
    if (!rolled_back) {
      co_return std::unexpected(std::move(rolled_back.error()));
    }
    co_return std::nullopt;
  }
  const auto live =
      co_await store::repo::session_archive::lock_live_session(**connection, session_id);
  if (!live) {
    co_return std::unexpected(live.error());
  }
  Moved moved;
  if (*live) {
    auto persisted = co_await affinity_repo::persist_activity_in_tx(
        **connection, session_id, std::move(writes.verdict), tuning);
    if (!persisted) {
      co_return std::unexpected(std::move(persisted.error()));
    }
    moved = std::move(*persisted);
    if (writes.episode) {
      const auto inserted =
          co_await episode::insert_in_tx(**connection, std::move(*writes.episode));
      if (!inserted) {
        co_return std::unexpected(inserted.error());
      }
    }
    for (journal::JournalInsert& row : writes.journal) {
      const auto inserted = co_await journal::insert_journal(**connection, std::move(row));
      if (!inserted) {
        co_return std::unexpected(inserted.error());
      }
    }
  }
  auto marked = co_await repo::mark_settled_in_tx(**connection, activity_id, now);
  if (!marked) {
    co_return std::unexpected(std::move(marked.error()));
  }
  auto committed = co_await store::commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return moved;
}

// The time zone the relationship's scan state holds; none for one that does not parse.
Checked<std::optional<core::tz::Zone>> stored_zone(store::Pool pool, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto scan = lift(co_await store::repo::scan_state::load(pool, instance_id));
  if (!scan) {
    co_return std::unexpected(scan.error());
  }
  std::optional<core::tz::Zone> zone;
  if (*scan && (*scan)->user_timezone) {
    if (const auto parsed = core::tz::Zone::from_name(*(*scan)->user_timezone)) {
      zone = *parsed;
    }
  }
  co_return zone;
}

bool is_demo(const chat::ChatSession& session) {
  const core::Value* const demo = core::detail::find_field(session.metadata, "is_demo");
  return demo != nullptr && demo->is_boolean() && demo->get<bool>();
}

// `settle_claimed`: settle a date this caller has claimed at `now`.
Checked<Settlement> settle_claimed(AppState state, repo::ActivityRecord activity,
                                   core::Timestamp now) {
  const store::Pool& pool = state.pool;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto turns = lift(co_await repo::substantive_turns(pool, activity.sub_session_id));
  if (!turns) {
    co_return std::unexpected(turns.error());
  }
  if (*turns == 0) {
    co_return co_await settle_quietly(state, std::move(activity), now);
  }
  // The parent while it is live: whose relationship, and whether a demo.
  const auto parent = lift(co_await chat::get_session(pool, activity.session_id));
  if (!parent) {
    co_return std::unexpected(parent.error());
  }
  if (!*parent || !(*parent)->instance_id) {
    co_return co_await settle_quietly(state, std::move(activity), now);
  }
  const core::Uuid instance_id = *(*parent)->instance_id;

  auto read =
      lift(co_await repo::transcript(pool, activity.sub_session_id, ACTIVITY_TRANSCRIPT_ROWS));
  if (!read) {
    co_return std::unexpected(std::move(read.error()));
  }
  auto& [rows, omitted] = *read;
  const auto opening =
      co_await invitation_and_reply(pool, activity.session_id, activity.message_id);
  if (!opening) {
    co_return std::unexpected(opening.error());
  }
  const auto persona = lift(co_await store::repo::persona::load_companion(pool, instance_id));
  if (!persona) {
    co_return std::unexpected(persona.error());
  }
  const std::string persona_name = *persona ? (*persona)->genome.name : std::string();
  const auto affinity = lift(co_await affinity_repo::load(pool, activity.session_id));
  if (!affinity) {
    co_return std::unexpected(affinity.error());
  }
  std::string payload = prompt::activity_judge_user_payload(
      persona_name, *affinity ? **affinity : core::Affinity::unrecorded(), opening->invitation,
      opening->reply, render_transcript(rows, persona_name), omitted);
  const Judged judged = co_await judge(state, activity.session_id, std::move(payload));
  const DateVerdict& verdict = judged.verdict;

  Writes writes;
  if (verdict.episode) {
    auto row = co_await episode_row(pool, instance_id, activity.sub_session_id, std::move(rows),
                                    omitted, *verdict.episode, judged.generation_id);
    if (!row) {
      co_return std::unexpected(std::move(row.error()));
    }
    writes.episode = std::move(*row);
  }
  const auto zone = co_await stored_zone(pool, instance_id);
  if (!zone) {
    co_return std::unexpected(zone.error());
  }
  const core::NaiveDate on =
      journal::local_date(activity.started_at.value_or(activity.created_at), *zone);
  writes.journal.push_back(journal::date(instance_id, activity.id, activity.message_id, on,
                                         activity.place, activity.content));
  for (const DateMoment& moment : verdict.moments) {
    writes.journal.push_back(
        journal::date_moment(instance_id, on, moment.kind, moment.summary, moment.due_on));
  }
  const core::AffinityTuning& tuning = state.config->affinity_tuning;
  const SplitFailures split = split_failures(judged.failures);
  constexpr std::int64_t MOST = std::numeric_limits<std::uint32_t>::max();
  writes.verdict = {
      .activity_id = activity.id,
      .grades = verdict.grades,
      .levels = verdict.levels,
      .weight = tuning.activity_weight(static_cast<std::uint32_t>(std::min(*turns, MOST)),
                                       repo::duration_of(activity)),
      .turns = *turns,
      .reason = verdict.reason,
      .boost = is_demo(**parent) ? tuning.demo_boost : 1.0,
      .growth_scale = 1.0,
      .generation_id = judged.generation_id,
      .llm_attempts = column_of(split.llm_attempts),
      .gateway_errors = column_of(split.gateway_errors),
      .journal_tz = *zone,
  };
  writes.verdict.growth_scale = co_await life_choice::growth_scale_for(pool, activity.session_id);

  auto written =
      lift(co_await write_settlement(pool, activity.session_id, std::move(writes), tuning, now));
  if (!written) {
    co_return std::unexpected(std::move(written.error()));
  }
  if (!*written) {
    auto stored = lift(co_await repo::get(pool, activity.id));
    if (!stored) {
      co_return std::unexpected(std::move(stored.error()));
    }
    if (!*stored) {
      co_return std::unexpected(
          AppError::sqlx(store::Error{.kind = store::ErrorKind::RowNotFound, .message = {}}));
    }
    co_return co_await stored_result(state, std::move(**stored));
  }
  activity.settled_at = now;
  Settlement out{.activity = std::move(activity), .affinity = std::nullopt, .deltas = std::nullopt};
  if (Moved& moved = **written) {
    out.affinity = std::move(moved->first);
    out.deltas = std::move(moved->second);
  }
  co_return out;
}

// `claim_and_settle`: claim the date, settle it, and release the claim when settling fails.
Checked<Settlement> claim_and_settle(AppState state, core::Uuid activity_id, core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto claim = lift(co_await repo::claim_settlement(
      state.pool, activity_id, now, core::Duration::seconds(SETTLE_CLAIM_STALE_SECS)));
  if (!claim) {
    co_return std::unexpected(std::move(claim.error()));
  }
  if (std::holds_alternative<repo::SettleClaim::Held>(claim->value)) {
    co_return std::unexpected(settling());
  }
  if (auto* const settled = std::get_if<repo::SettleClaim::Settled>(&claim->value)) {
    co_return co_await stored_result(state, std::move(settled->activity));
  }
  auto settled = co_await settle_claimed(
      state, std::move(std::get<repo::SettleClaim::Claimed>(claim->value).activity), now);
  if (!settled) {
    log::warn(kTarget, std::format("activity settlement failed: {} activity_id={}",
                                   to_string(settled.error()), activity_id.to_string()));
    const auto released = co_await repo::release_claim(state.pool, activity_id, now);
    if (!released) {
      log::warn(kTarget, std::format("activity settlement claim release failed: {} activity_id={}",
                                     store::to_string(released.error()), activity_id.to_string()));
    }
  }
  co_return settled;
}

// How a settlement's task hands its result to the caller that waits for it.
struct Handoff {
  explicit Handoff(const asio::any_io_executor& executor) : done(executor) {}

  Notify done;
  std::optional<std::expected<Settlement, AppError>> result;
};

asio::awaitable<void> settle_task(AppState state, core::Uuid activity_id, core::Timestamp now,
                                  std::shared_ptr<Handoff> handoff) {
  try {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    handoff->result = co_await claim_and_settle(state, activity_id, now);
  } catch (...) {
    handoff->result =
        std::unexpected(AppError::internal("activity settlement task failed: the task panicked"));
    handoff->done.notify_one();
    throw;
  }
  handoff->done.notify_one();
}

} // namespace

AppError ended() { return conflict("activity_ended", "this date has ended", "这次约会已经结束"); }

DateVerdict parse_date_verdict(std::string_view raw) {
  AffinityVerdict scored = parse_affinity_eval(raw);
  DateVerdict out{
      .grades = scored.grades,
      .levels = scored.levels,
      .reason = std::move(scored.reason),
      .episode = std::nullopt,
      .moments = {},
  };
  const auto reply =
      parse_llm_json<core::Value>(raw, [](JsonReader& reader) { return reader.read_value(); });
  if (!reply) {
    return out;
  }
  if (const std::string* const text = text_of(*reply, "episode")) {
    const std::string_view summary = core::trim(*text);
    if (!summary.empty() && core::char_count(summary) <= episode::EPISODE_MAX_CHARS) {
      out.episode = summary;
    }
  }
  const core::Value* const moments = core::detail::find_field(*reply, "moments");
  if (moments != nullptr && moments->is_array()) {
    for (const core::Value& item : *moments) {
      if (auto moment = date_moment(item)) {
        out.moments.push_back(std::move(*moment));
      }
    }
  }
  return out;
}

asio::awaitable<std::expected<TurnSession, store::Error>> turn_session(store::Pool pool,
                                                                       core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto activity = co_await repo::by_sub_session(pool, session_id);
  if (!activity) {
    co_return std::unexpected(std::move(activity.error()));
  }
  const core::Uuid relationship = *activity ? (*activity)->session_id : session_id;
  co_return TurnSession{.relationship = relationship, .activity = std::move(*activity)};
}

asio::awaitable<std::expected<void, AppError>>
admit_send(AppState state, store::repo::chat::ChatSession session, core::Uuid instance_id,
           std::string client_msg_id, std::optional<core::UserAction> action, bool byoc,
           core::Timestamp now) {
  using Out = std::expected<void, AppError>;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto held =
      co_await chat::has_user_message(state.pool, session.id, std::move(client_msg_id));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!held) {
    co_return std::unexpected(AppError::sqlx(held.error()));
  }
  if (*held) {
    co_return Out{};
  }
  const bool invites = action && std::holds_alternative<core::UserAction::Date>(action->value);

  if (session.channel == "activity") {
    const auto date = co_await repo::by_sub_session(state.pool, session.id);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    if (!date) {
      co_return std::unexpected(AppError::sqlx(date.error()));
    }
    if (!*date || (*date)->status_at(now) != repo::ActivityStatus::Ongoing) {
      co_return std::unexpected(ended());
    }
    if (invites) {
      co_return std::unexpected(in_progress());
    }
    co_return Out{};
  }

  if (invites) {
    if (byoc) {
      co_return std::unexpected(byoc::unsupported("date invitations"));
    }
    const auto pending =
        co_await store::repo::life_choices::pending_for_instance(state.pool, instance_id, now);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    if (!pending) {
      co_return std::unexpected(AppError::sqlx(pending.error()));
    }
    if (*pending) {
      co_return std::unexpected(choice_pending());
    }
  }

  const auto unsettled = co_await repo::unsettled_for_instance(state.pool, instance_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!unsettled) {
    co_return std::unexpected(AppError::sqlx(unsettled.error()));
  }
  if (!*unsettled) {
    co_return Out{};
  }
  switch ((*unsettled)->status_at(now)) {
  case repo::ActivityStatus::Ongoing:
    co_return std::unexpected(in_progress());
  case repo::ActivityStatus::Ended: {
    auto settled = co_await settle(state, (*unsettled)->id, now);
    if (!settled) {
      co_return std::unexpected(std::move(settled.error()));
    }
    break;
  }
  case repo::ActivityStatus::Settled:
    break;
  }
  co_return Out{};
}

asio::awaitable<std::expected<Settlement, AppError>> settle(AppState state, core::Uuid activity_id,
                                                            core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const auto handoff = std::make_shared<Handoff>(executor);
  spawn(executor, settle_task(std::move(state), activity_id, now, handoff));
  co_await handoff->done.notified();
  // The task writes the result before it wakes the caller.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  co_return std::move(*handoff->result);
}

} // namespace eros::server::pipeline::activity
