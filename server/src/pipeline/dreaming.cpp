// SPDX-License-Identifier: MIT
#include "pipeline/dreaming.hpp"

#include "app_state.hpp"
#include "log.hpp"
#include "pipeline/dreaming/scan.hpp"
#include "pipeline/interval.hpp"

#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/embedding.hpp"
#include "eros/llm/error.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/journal.hpp"
#include "eros/store/repo/scan_state.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline::dreaming {

namespace {

namespace asio = boost::asio;
namespace journal = store::repo::journal;
namespace scan_state = store::repo::scan_state;

constexpr std::string_view TARGET = "eros_engine_cpp::pipeline::dreaming";
// Relationships one tick claims.
constexpr std::int64_t PICK_BATCH = 10;
// Journal rows one tick embeds.
constexpr std::int64_t EMBED_BATCH = 100;

void warn(core::Uuid instance_id, std::string_view what, const store::Error& error) {
  log::warn(TARGET, std::format("dreaming: {} failed: {} instance_id={}", what,
                                store::to_string(error), instance_id.to_string()));
}

// When the user row was sent, while its session is not archived.
asio::awaitable<std::expected<std::optional<core::Timestamp>, store::Error>>
sent_at_of(store::Pool pool, core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await store::query_scalar<core::Timestamp>(
      "SELECT m.sent_at FROM engine.chat_messages m JOIN engine.chat_sessions s ON s.id = "
      "m.session_id WHERE m.id = $1 AND NOT s.archived")
      .bind(user_message_id)
      .fetch_optional(**connection);
}

// Journals the first meeting unless it is journaled already: dated by the pair's earliest chat
// row, else by `fallback`.
asio::awaitable<void> journal_first_meet(store::Pool pool, core::Uuid instance_id,
                                         core::Timestamp fallback,
                                         std::optional<core::tz::Zone> tz) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto on = co_await journal::first_meet_date(pool, instance_id, tz);
  if (!on) {
    warn(instance_id, "first-meeting date read", on.error());
  }
  const core::NaiveDate date = on && *on ? **on : journal::local_date(fallback, tz);
  const auto written = co_await journal::insert(pool, journal::first_meet(instance_id, date));
  if (!written) {
    warn(instance_id, "first-meeting journal write", written.error());
  }
}

// The newest `sent_at` of the rows `ids`; none when none of them is left.
asio::awaitable<std::expected<std::optional<core::Timestamp>, store::Error>>
newest_of(store::Pool pool, std::vector<core::Uuid> ids) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await store::query_scalar<std::optional<core::Timestamp>>(
      "SELECT max(sent_at) FROM engine.chat_messages WHERE id = ANY($1)")
      .bind(ids)
      .fetch_one(**connection);
}

// `embed_pending_journal`: up to `EMBED_BATCH` journal rows without a vector, embedded in one call.
// How many were stored; what failed is logged, and its rows wait for the next tick.
asio::awaitable<std::size_t> embed_pending_journal(AppState state) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto pending = co_await journal::pending_embeddings(state.pool, EMBED_BATCH);
  if (!pending) {
    log::warn(TARGET,
              "dreaming: pending journal read failed: " + store::to_string(pending.error()));
    co_return 0;
  }
  if (pending->empty()) {
    co_return 0;
  }
  const std::size_t count = pending->size();
  std::vector<std::string> texts;
  for (auto& [id, summary] : *pending) {
    texts.push_back(std::move(summary));
  }
  auto vectors = co_await state.embed->embed_documents(std::move(texts));
  if (!vectors) {
    log::warn(TARGET, std::format("dreaming: journal embed failed: {} rows={}",
                                  llm::error::to_string(vectors.error()), count));
    co_return 0;
  }
  if (vectors->size() != count) {
    log::warn(TARGET, std::format("dreaming: journal embed returned a different count; nothing "
                                  "written rows={} vectors={}",
                                  count, vectors->size()));
    co_return 0;
  }
  std::vector<std::pair<core::Uuid, std::vector<float>>> rows;
  rows.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    rows.emplace_back((*pending)[i].first, std::move((*vectors)[i]));
  }
  const auto stored = co_await journal::set_embeddings(state.pool, std::move(rows));
  if (!stored) {
    log::warn(TARGET, std::format("dreaming: journal vectors write failed: {} rows={}",
                                  store::to_string(stored.error()), count));
    co_return 0;
  }
  co_return count;
}

} // namespace

asio::awaitable<std::optional<scan_state::Bumped>>
bump_relationship(store::Pool pool, core::Uuid instance_id, core::Uuid user_message_id,
                  std::optional<core::tz::Zone> user_timezone) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto sent_at = co_await sent_at_of(pool, user_message_id);
  if (!sent_at) {
    warn(instance_id, "user row read", sent_at.error());
    co_return std::nullopt;
  }
  if (!*sent_at) {
    co_return std::nullopt;
  }
  std::optional<std::string> zone;
  if (user_timezone) {
    zone = user_timezone->name();
  }
  const auto bumped = co_await scan_state::bump(pool, instance_id, **sent_at, zone);
  if (!bumped) {
    warn(instance_id, "turn count", bumped.error());
    co_return std::nullopt;
  }
  if (*bumped && ((*bumped)->created || (*bumped)->pending_turns == 1)) {
    co_await journal_first_meet(pool, instance_id, **sent_at, user_timezone);
  }
  co_return *bumped;
}

asio::awaitable<void> scan_if_due(AppState state, core::Uuid instance_id, scan_state::Bumped bumped,
                                  core::Uuid user_message_id, std::vector<core::Uuid> produced) {
  if (state.config->dreaming_tick == config::Seconds::zero() ||
      bumped.pending_turns < scan_state::SCAN_K || !state.model_config->resolve_dreaming_scan()) {
    co_return;
  }
  std::vector<core::Uuid> ids = std::move(produced);
  ids.insert(ids.begin(), user_message_id);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto bound = co_await newest_of(state.pool, std::move(ids));
  if (!bound) {
    warn(instance_id, "scan bound read", bound.error());
    co_return;
  }
  if (!*bound) {
    co_return;
  }
  const auto claimed = co_await scan_state::claim(
      state.pool, instance_id, state.config->dreaming_claim_stale_threshold, scan_state::SCAN_K);
  if (!claimed) {
    warn(instance_id, "scan claim", claimed.error());
    co_return;
  }
  if (*claimed) {
    co_await scan_instance(state, instance_id, **bound);
  }
}

asio::awaitable<SweepTally> sweep_once(AppState state) {
  SweepTally tally;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  tally.embedded = co_await embed_pending_journal(state);
  const auto claimed =
      co_await scan_state::claim_due(state.pool, state.config->dreaming_idle_threshold,
                                     state.config->dreaming_claim_stale_threshold, PICK_BATCH);
  if (!claimed) {
    log::warn(TARGET, "dreaming: claim failed: " + store::to_string(claimed.error()));
    co_return tally;
  }
  for (const core::Uuid instance_id : *claimed) {
    const auto held = co_await scan_state::refresh_claim(state.pool, instance_id);
    if (!held) {
      // The claim stays as it was, and goes stale into a later tick.
      warn(instance_id, "refreshing the claim", held.error());
    }
    if (!held || !*held) {
      ++tally.skipped;
      continue;
    }
    switch (co_await scan_instance(state, instance_id, core::utc_now())) {
    case ScanOutcome::Ok:
      ++tally.ok;
      break;
    case ScanOutcome::Empty:
      ++tally.empty;
      break;
    case ScanOutcome::Failed:
      ++tally.failed;
      break;
    }
  }
  co_return tally;
}

asio::awaitable<void> sweeper(AppState state) {
  const config::Env& cfg = *state.config;
  log::info(TARGET, std::format("dreaming sweeper starting interval={}s idle={}s claim_stale={}s",
                                cfg.dreaming_tick.count(), cfg.dreaming_idle_threshold.count(),
                                cfg.dreaming_claim_stale_threshold.count()));
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  Interval interval(executor, cfg.dreaming_tick);
  while (true) {
    co_await interval.tick();
    const SweepTally tally = co_await sweep_once(state);
    if (tally != SweepTally{}) {
      log::info(TARGET,
                std::format("dreaming: relationships swept embedded={} ok={} empty={} "
                            "failed={} skipped={}",
                            tally.embedded, tally.ok, tally.empty, tally.failed, tally.skipped));
    }
  }
}

} // namespace eros::server::pipeline::dreaming
