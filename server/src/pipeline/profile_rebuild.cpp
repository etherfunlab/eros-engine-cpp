// SPDX-License-Identifier: MIT
#include "pipeline/profile_rebuild.hpp"

#include "app_state.hpp"
#include "log.hpp"
#include "pipeline/interval.hpp"
#include "pipeline/signals.hpp"
#include "prompt/insight.hpp"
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
#include "eros/store/repo/human_fact.hpp"
#include "eros/store/repo/human_insight.hpp"
#include "eros/store/repo/insight.hpp"
#include "eros/store/repo/journal.hpp"
#include "eros/store/repo/lib.hpp"
#include "eros/store/repo/profile_state.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace eros::server::pipeline::profile_rebuild {

namespace {

namespace asio = boost::asio;
namespace human_fact = store::repo::human_fact;
namespace human_insight = store::repo::human_insight;
namespace profile_state = store::repo::profile_state;
using core::Value;
using human_fact::HumanFactRow;
using profile_state::ClaimToken;

constexpr std::string_view PROFILE_REBUILD_TASK = "profile_rebuild";
constexpr std::string_view TARGET = "eros_engine_cpp::pipeline::profile_rebuild";

void warn(core::Uuid user_id, std::string_view what, const store::Error& error) {
  log::warn(TARGET, std::format("profile rebuild: {} failed: {} user_id={}", what,
                                store::to_string(error), user_id.to_string()));
}

// The line's characters and the newline that joins it to the next.
std::size_t line_cost(std::string_view line) { return core::char_count(line) + 1; }

std::string ledger_line(const HumanFactRow& row) {
  const std::string persistence =
      row.persistence == "unknown" ? "" : std::format("持续性: {}；", row.persistence);
  const std::string frequency =
      row.occurrences > 1 ? std::format("，×{}，{} 个会话", row.occurrences, row.session_count)
                          : "";
  return std::format("- {}（证据: {}；{}复现: {}{}；最近 {}）", row.content, row.evidence_type,
                     persistence, human_fact::as_str(row.recurrence()), frequency,
                     store::repo::journal::local_date(row.last_seen_at, std::nullopt).to_string());
}

// `write_profile_event`: the rebuild's audit row, which belongs to no session. `payload` is the
// model's object, so that a value the projection dropped can still be read.
asio::awaitable<void> write_profile_event(AppState state, core::Uuid user_id, std::string status,
                                          Value payload, std::optional<std::string> generation_id) {
  store::repo::insight::InsightEventInsert event{
      .run_id = new_v4(),
      .user_id = user_id,
      .session_id = std::nullopt,
      .message_id = std::nullopt,
      .stage = "profile",
      .status = std::move(status),
      .payload = std::move(payload),
      .generation_id = std::move(generation_id),
  };
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto written = co_await store::repo::insight::record(state.pool, std::move(event));
  if (!written) {
    log::warn(TARGET,
              "insight event (profile) persist failed: " + store::to_string(written.error()));
  }
}

// `clear`: a ledger that supports no profile empties the one there is, so that no deleted fact
// outlives its rebuild. None when the claim was gone.
asio::awaitable<std::optional<RebuildOutcome>> clear(AppState state, core::Uuid user_id,
                                                     ClaimToken token) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto held = co_await human_insight::clear_profile_if_claimed(state.pool, user_id, token);
  if (!held) {
    warn(user_id, "clearing the profile", held.error());
    co_return RebuildOutcome::Failed;
  }
  if (!*held) {
    co_return std::nullopt;
  }
  co_return RebuildOutcome::Empty;
}

// `strike_out_clear`: a rebuild owed to a deleted fact clears the profile on its last allowed
// failure, or the fact would stay in it until the next new one. Any other failure keeps it.
asio::awaitable<void> strike_out_clear(AppState state, core::Uuid user_id, ClaimToken token) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto row = co_await profile_state::load(state.pool, user_id);
  if (!row) {
    warn(user_id, "reading the state row", row.error());
    co_return;
  }
  if (!*row || !(*row)->rebuild_due ||
      (*row)->rebuild_failures + 1 < profile_state::MAX_REBUILD_FAILURES) {
    co_return;
  }
  const auto cleared = co_await human_insight::clear_profile_if_claimed(state.pool, user_id, token);
  if (!cleared) {
    warn(user_id, "clearing a struck-out profile", cleared.error());
  }
}

llm::openrouter::ChatRequest rebuild_request(const AppState& state,
                                             std::span<const HumanFactRow> rows) {
  const llm::model_config::ResolvedModel resolved = state.model_config->resolve_profile_rebuild();
  llm::openrouter::ChatRequest request;
  request.model = resolved.model;
  request.fallback_model = resolved.fallback_model;
  request.messages.push_back({
      .role = "user",
      .content = prompt::profile_rebuild_prompt(render_ledger(rows, LEDGER_BUDGET_CHARS)),
  });
  request.temperature = static_cast<float>(resolved.temperature);
  request.max_tokens = resolved.max_tokens;
  request.sampling = resolved.sampling;
  request.user = PROFILE_REBUILD_AUDIT_USER;
  request.task = PROFILE_REBUILD_TASK;
  return request;
}

// The columns of the model's profile, less what the ledger cannot support however the model
// answered: facts from roleplay alone give nothing but kinks, and no fact about health gives no
// mental health.
human_insight::ProjectedColumns supported_columns(const Value& profile,
                                                  std::span<const HumanFactRow> rows) {
  human_insight::ProjectedColumns columns = human_insight::project_profile(profile);
  if (std::ranges::all_of(rows, [](const HumanFactRow& row) {
        return row.evidence_type == "roleplay_expression";
      })) {
    human_insight::ProjectedColumns kinks;
    kinks.kinks = std::move(columns.kinks);
    columns = std::move(kinks);
  }
  if (std::ranges::none_of(rows, [](const HumanFactRow& row) {
        return row.domain == "health" || row.domain == "mental_health";
      })) {
    columns.mental_health.reset();
  }
  return columns;
}

// `rebuild`: none when the claim was gone before the write; the state row is then not this
// rebuild's to settle.
asio::awaitable<std::optional<RebuildOutcome>> rebuild(AppState state, core::Uuid user_id,
                                                       ClaimToken token) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto rows = co_await human_fact::list_for_user(state.pool, user_id);
  if (!rows) {
    warn(user_id, "ledger read", rows.error());
    co_return RebuildOutcome::Failed;
  }
  // The prompt admits a passing fact only once it has come up in several sessions, so a ledger
  // without any other fact is not worth a call, and an empty one neither.
  const bool usable = std::ranges::any_of(*rows, [](const HumanFactRow& row) {
    return row.persistence != "transient" ||
           row.recurrence() == human_fact::Recurrence::RepeatedAcrossSessions;
  });
  if (!usable) {
    co_return co_await clear(state, user_id, token);
  }

  // A failed call has no audit row: the table holds what models said.
  const auto response = co_await state.openrouter->execute(rebuild_request(state, *rows));
  if (!response) {
    log::warn(TARGET, std::format("profile rebuild: LLM call failed: {} user_id={}",
                                  to_string(response.error()), user_id.to_string()));
    co_return RebuildOutcome::Failed;
  }
  auto generation_id =
      co_await record_generation(state.pool, GenerationRecord{
                                                 .task = std::string(PROFILE_REBUILD_TASK),
                                                 .session_id = std::nullopt,
                                                 .generation_id = response->generation_id,
                                                 .model = response->model,
                                                 .served_model = response->model,
                                                 .usage = response->usage,
                                             });

  const std::string_view raw = core::trim(response->reply);
  auto profile =
      parse_llm_json<Value>(raw, [](core::json::JsonReader& in) { return in.read_value(); });
  // JSON that is no object is an answer to ask for again, not a profile with nothing in it.
  if (!profile || !profile->is_object()) {
    Value payload = store::repo::parse_error_payload(raw);
    if (response->finish_reason) {
      payload["finish_reason"] = *response->finish_reason;
    }
    co_await write_profile_event(state, user_id, "parse_error", std::move(payload),
                                 std::move(generation_id));
    co_return RebuildOutcome::Failed;
  }

  human_insight::ProjectedColumns columns = supported_columns(*profile, *rows);
  // The same ledger would give the same answer again, so an empty profile settles the count.
  if (columns.is_empty()) {
    co_await write_profile_event(state, user_id, "empty", std::move(*profile),
                                 std::move(generation_id));
    co_return co_await clear(state, user_id, token);
  }
  const auto written = co_await human_insight::replace_profile_if_claimed(
      state.pool, user_id, token, std::move(columns));
  if (!written) {
    warn(user_id, "profile write", written.error());
    co_return RebuildOutcome::Failed;
  }
  if (!*written) {
    log::info(TARGET, std::format("profile rebuild: claim gone before the write, profile not "
                                  "written user_id={}",
                                  user_id.to_string()));
    co_return std::nullopt;
  }
  co_await write_profile_event(state, user_id, "ok", std::move(*profile), std::move(generation_id));
  co_return RebuildOutcome::Ok;
}

} // namespace

std::string render_ledger(std::span<const HumanFactRow> rows, std::size_t budget) {
  std::vector<const HumanFactRow*> ranked;
  ranked.reserve(rows.size());
  for (const HumanFactRow& row : rows) {
    ranked.push_back(&row);
  }
  std::ranges::stable_sort(ranked, [](const HumanFactRow* a, const HumanFactRow* b) {
    return std::tie(b->occurrences, b->last_seen_at) < std::tie(a->occurrences, a->last_seen_at);
  });

  // Each group's domain, and its lines under their header.
  std::vector<std::pair<std::string_view, std::string>> groups;
  std::size_t used = 0;
  for (const HumanFactRow* row : ranked) {
    const std::string line = ledger_line(*row);
    const auto group =
        std::ranges::find(groups, row->domain, &std::pair<std::string_view, std::string>::first);
    const std::string header = "## " + row->domain;
    const std::size_t cost =
        line_cost(line) + (group == groups.end() ? line_cost(header) : std::size_t{0});
    // No newline follows the last line.
    if (used + cost - 1 > budget) {
      break;
    }
    used += cost;
    if (group == groups.end()) {
      groups.emplace_back(row->domain, std::format("{}\n{}", header, line));
    } else {
      group->second += '\n';
      group->second += line;
    }
  }

  std::string out;
  for (const auto& [domain, lines] : groups) {
    if (!out.empty()) {
      out += '\n';
    }
    out += lines;
  }
  return out;
}

asio::awaitable<RebuildOutcome> rebuild_user(AppState state, core::Uuid user_id, ClaimToken token) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto outcome = co_await rebuild(state, user_id, token);
  if (!outcome) {
    co_return RebuildOutcome::Empty;
  }
  std::expected<void, store::Error> released;
  if (*outcome == RebuildOutcome::Failed) {
    co_await strike_out_clear(state, user_id, token);
    released = co_await profile_state::finish_failed(state.pool, user_id, token);
  } else {
    released = co_await profile_state::finish_ok(state.pool, user_id, token);
  }
  // A claim that is not released goes stale, and the user is claimed again.
  if (!released) {
    warn(user_id, "releasing the claim", released.error());
  }
  co_return *outcome;
}

asio::awaitable<RebuildTally>
rebuild_claimed(AppState state, std::vector<std::tuple<core::Uuid, ClaimToken>> claimed) {
  RebuildTally tally;
  for (const auto& [user_id, token] : claimed) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto refreshed = co_await profile_state::refresh_claim(state.pool, user_id, token);
    if (!refreshed) {
      warn(user_id, "refreshing the claim", refreshed.error());
    }
    if (!refreshed || !*refreshed) {
      ++tally.skipped;
      continue;
    }
    const RebuildOutcome outcome = co_await rebuild_user(state, user_id, **refreshed);
    switch (outcome) {
    case RebuildOutcome::Ok:
      ++tally.ok;
      break;
    case RebuildOutcome::Empty:
      ++tally.empty;
      break;
    case RebuildOutcome::Failed:
      ++tally.failed;
      break;
    }
  }
  co_return tally;
}

asio::awaitable<void> sweeper(AppState state) {
  const config::ProfileRebuildConfig& cfg = state.config->profile_rebuild;
  log::info(TARGET,
            std::format("profile rebuild sweeper starting tick={}s idle={}s "
                        "claim_stale={}s batch={}",
                        cfg.tick.count(), cfg.idle.count(), cfg.claim_stale.count(), cfg.batch));
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  Interval interval(executor, cfg.tick);
  while (true) {
    co_await interval.tick();
    auto claimed =
        co_await profile_state::claim_due(state.pool, cfg.idle, cfg.claim_stale, cfg.batch);
    if (!claimed) {
      log::warn(TARGET, "profile rebuild claim failed: " + store::to_string(claimed.error()));
      continue;
    }
    if (claimed->empty()) {
      continue;
    }
    const RebuildTally tally = co_await rebuild_claimed(state, std::move(*claimed));
    log::info(TARGET, std::format("profile rebuild: users swept ok={} empty={} failed={} "
                                  "skipped={}",
                                  tally.ok, tally.empty, tally.failed, tally.skipped));
  }
}

} // namespace eros::server::pipeline::profile_rebuild
