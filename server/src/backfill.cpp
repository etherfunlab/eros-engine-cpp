// SPDX-License-Identifier: MIT
#include "backfill.hpp"

#include "app_state.hpp"
#include "log.hpp"
#include "pipeline/dreaming/scan.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/scan_state.hpp"

#include <boost/asio/awaitable.hpp>

#include "rust_parse.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::backfill {

namespace {

namespace asio = boost::asio;
namespace scan_state = store::repo::scan_state;
using pipeline::dreaming::ARC_FOLD_EVERY;
using pipeline::dreaming::MAX_ROWS_PER_SCAN;
using pipeline::dreaming::ScanMode;
using pipeline::dreaming::ScanOutcome;
using pipeline::dreaming::SegmentPlan;
using scan_state::BackfillRow;

constexpr std::string_view TARGET = "eros_engine_cpp::backfill";

void warn(core::Uuid instance_id, std::string_view what, const store::Error& error) {
  log::warn(TARGET, std::format("backfill: {} failed: {} instance_id={}", what,
                                store::to_string(error), instance_id.to_string()));
}

// `parse_count`: a `u32`.
std::expected<std::int64_t, std::string> parse_count(std::string_view flag,
                                                     std::string_view value) {
  const auto count = llm::detail::parse_usize(value);
  if (!count || *count > std::numeric_limits<std::uint32_t>::max()) {
    return std::unexpected(std::format("{}: not a count: {}", flag, value));
  }
  return static_cast<std::int64_t>(*count);
}

// A relationship opened for the backfill: its state and the rows left.
struct Opened {
  scan_state::ScanState st;
  std::vector<BackfillRow> rows;
};

// The relationship's state, created here with its cursor at the newest row when it has none, and
// its window; none when it has no rows to open on. The first meeting is not journaled: the backfill
// knows no time zone, and the relationship's next live turn does it in the user's.
asio::awaitable<std::expected<std::optional<Opened>, store::Error>> open(AppState state,
                                                                         core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto ensured = co_await scan_state::ensure_for_backfill(state.pool, instance_id);
  if (!ensured) {
    co_return std::unexpected(std::move(ensured.error()));
  }
  auto st = co_await scan_state::load(state.pool, instance_id);
  if (!st) {
    co_return std::unexpected(std::move(st.error()));
  }
  if (!*st) {
    co_return std::nullopt;
  }
  auto rows = co_await scan_state::backfill_window(state.pool, instance_id,
                                                   !state.config->dreaming_voice_disabled);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  co_return Opened{.st = std::move(**st), .rows = std::move(*rows)};
}

// `backfill_instance`: one relationship's window, segment by segment. The tally of it.
asio::awaitable<Tally> backfill_instance(AppState state, core::Uuid instance_id) {
  Tally tally;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto opened = co_await open(state, instance_id);
  if (!opened) {
    warn(instance_id, "reading the relationship", opened.error());
    ++tally.skipped;
    co_return tally;
  }
  if (!*opened || (*opened)->rows.empty()) {
    co_return tally;
  }
  const scan_state::ScanState& st = (*opened)->st;
  const std::vector<BackfillRow>& rows = (*opened)->rows;
  core::Timestamp after =
      st.backfilled_through_at.value_or(rows.front().sent_at - core::Duration::microseconds(1));
  for (const Segment& segment : segments(rows)) {
    const core::Timestamp bound = rows[segment.end - 1].sent_at;
    // What the retired memory sweeper has extracted is in the profile layer already.
    const bool unextracted =
        std::ranges::any_of(std::span(rows).subspan(segment.start, segment.end - segment.start),
                            &BackfillRow::unextracted);
    const auto claimed = co_await scan_state::claim_for_backfill(
        state.pool, instance_id, state.config->dreaming_claim_stale_threshold);
    if (!claimed) {
      warn(instance_id, "claim", claimed.error());
      ++tally.skipped;
      co_return tally;
    }
    if (!*claimed) {
      log::info(TARGET, std::format("backfill: claimed by a scan or gone; left to the next run "
                                    "instance_id={}",
                                    instance_id.to_string()));
      ++tally.skipped;
      co_return tally;
    }
    const auto outcome = co_await pipeline::dreaming::scan_segment(
        state, st,
        SegmentPlan{
            .after = after,
            .bound = bound,
            .mode = unextracted ? ScanMode::Backfill : ScanMode::BackfillWithoutMemories,
        });
    const auto released = co_await scan_state::release_claim(state.pool, instance_id);
    if (!released) {
      warn(instance_id, "releasing the claim", released.error());
    }
    switch (outcome) {
    case ScanOutcome::Ok:
      ++tally.ok;
      break;
    case ScanOutcome::Empty:
      ++tally.empty;
      break;
    case ScanOutcome::Failed:
      ++tally.failed;
      co_return tally;
    }
    after = bound;
  }
  co_return tally;
}

} // namespace

std::expected<BackfillArgs, std::string> parse_args(std::span<const std::string_view> args) {
  BackfillArgs parsed;
  std::optional<std::int64_t> min_rows;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string_view flag = args[i];
    if (flag == "--dry-run") {
      parsed.dry_run = true;
      continue;
    }
    if (flag != "--min-rows" && flag != "--limit" && flag != "--instance") {
      return std::unexpected(std::format("unknown flag: {}", flag));
    }
    if (++i == args.size()) {
      return std::unexpected(std::format("{} needs a value", flag));
    }
    const std::string_view value = args[i];
    if (flag == "--instance") {
      parsed.instance = core::Uuid::parse(value);
      if (!parsed.instance) {
        return std::unexpected(std::format("--instance: not a UUID: {}", value));
      }
      continue;
    }
    const auto count = parse_count(flag, value);
    if (!count) {
      return std::unexpected(count.error());
    }
    (flag == "--limit" ? parsed.limit : min_rows) = *count;
  }
  // A relationship named on its own is backfilled however short.
  parsed.min_rows = min_rows.value_or(parsed.instance ? 1 : 20);
  return parsed;
}

asio::awaitable<std::expected<std::vector<InstancePlan>, store::Error>>
plan(store::Pool pool, BackfillArgs args, bool include_voice) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto candidates = co_await scan_state::instances_with_history(pool, args.min_rows, args.limit,
                                                                args.instance, include_voice);
  if (!candidates) {
    co_return std::unexpected(std::move(candidates.error()));
  }
  std::vector<InstancePlan> plans;
  for (const auto& [instance_id, counted] : *candidates) {
    auto rows = co_await scan_state::backfill_window(pool, instance_id, include_voice);
    if (!rows) {
      co_return std::unexpected(std::move(rows.error()));
    }
    auto st = co_await scan_state::load(pool, instance_id);
    if (!st) {
      co_return std::unexpected(std::move(st.error()));
    }
    const std::size_t waiting =
        *st ? static_cast<std::size_t>(std::max((*st)->episodes_since_arc, 0)) : 0;
    const std::size_t calls = segments(*rows).size();
    plans.push_back({
        .instance_id = instance_id,
        .rows = rows->size(),
        .segments = calls,
        .arc_rewrites = (waiting + calls) / static_cast<std::size_t>(ARC_FOLD_EVERY),
    });
  }
  co_return plans;
}

std::string render_plan(std::span<const InstancePlan> plans) {
  std::string out = std::format("{:<36}  {:>8}  {:>8}\n", "instance_id", "rows", "segments");
  InstancePlan total;
  for (const InstancePlan& one : plans) {
    out +=
        std::format("{:<36}  {:>8}  {:>8}\n", one.instance_id.to_string(), one.rows, one.segments);
    total.rows += one.rows;
    total.segments += one.segments;
    total.arc_rewrites += one.arc_rewrites;
  }
  out += std::format("{} relationships, {} rows: {} scan calls, about {} arc rewrites\n",
                     plans.size(), total.rows, total.segments, total.arc_rewrites);
  return out;
}

std::vector<Segment> segments(std::span<const BackfillRow> rows) {
  const auto cap = static_cast<std::size_t>(MAX_ROWS_PER_SCAN);
  std::vector<Segment> out;
  std::size_t start = 0;
  while (start < rows.size()) {
    if (rows.size() - start <= cap) {
      out.push_back({.start = start, .end = rows.size()});
      break;
    }
    // The end after the last row of the segment that a later row and, for `reply`, only a reply
    // may close.
    const auto cut = [&](bool reply) -> std::optional<std::size_t> {
      for (std::size_t end = start + cap; end > start; --end) {
        if (rows[end].sent_at != rows[end - 1].sent_at && (!reply || rows[end - 1].assistant)) {
          return end;
        }
      }
      return std::nullopt;
    };
    std::optional<std::size_t> end = cut(true);
    if (!end) {
      end = cut(false);
    }
    out.push_back({.start = start, .end = end.value_or(start + cap)});
    start = out.back().end;
    const core::Timestamp through = rows[start - 1].sent_at;
    while (start < rows.size() && rows[start].sent_at == through) {
      ++start;
    }
  }
  return out;
}

asio::awaitable<Tally> run(AppState state, std::vector<InstancePlan> plans) {
  Tally tally;
  for (const InstancePlan& one : plans) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const Tally of = co_await backfill_instance(state, one.instance_id);
    tally.ok += of.ok;
    tally.empty += of.empty;
    tally.failed += of.failed;
    tally.skipped += of.skipped;
  }
  co_return tally;
}

} // namespace eros::server::backfill
