// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `backfill.rs`, the `backfill-dreaming` subcommand: the operator's pass of the
// relationship scanner over the history before live scanning. Live scanning starts at the cursor a
// relationship's state was created with; what lies before it is read here, oldest first, each
// segment by the normal scan. Progress is `backfilled_through_at`, so a run that stops goes on
// where it stopped. Each segment is one paid call, and a dry run counts them.

#include "app_state.hpp"

#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/scan_state.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::backfill {

inline constexpr std::string_view USAGE =
    "usage: eros-engine-cpp backfill-dreaming [--dry-run] [--min-rows N] [--limit N] "
    "[--instance UUID]";

struct BackfillArgs {
  bool dry_run = false;
  // Relationships with fewer rows left are passed over; 20 by default, 1 with `--instance`.
  std::int64_t min_rows = 20;
  // At most this many relationships, most history first.
  std::optional<std::int64_t> limit = std::nullopt;
  // This relationship only.
  std::optional<core::Uuid> instance = std::nullopt;

  bool operator==(const BackfillArgs&) const = default;
};

// `BackfillArgs::parse`: the flags after the subcommand. The error names the one refused.
std::expected<BackfillArgs, std::string> parse_args(std::span<const std::string_view> args);

// `InstancePlan`: what a run would do for one relationship.
struct InstancePlan {
  core::Uuid instance_id;
  // Rows left before the live cursor.
  std::size_t rows = 0;
  // Scan calls those rows take.
  std::size_t segments = 0;
  // Arc rewrites they imply at one episode per segment, the episodes that already wait for one
  // counted in.
  std::size_t arc_rewrites = 0;

  bool operator==(const InstancePlan&) const = default;
};

// `Tally`: the segments of a run by outcome, and the relationships it left to the next.
struct Tally {
  std::uint32_t ok = 0;
  std::uint32_t empty = 0;
  std::uint32_t failed = 0;
  std::uint32_t skipped = 0;

  bool operator==(const Tally&) const = default;
};

// `plan`: each candidate relationship's rows, segments and implied arc rewrites. Reads only: a
// relationship without scan state is planned on its whole history, the window a run opens it with.
boost::asio::awaitable<std::expected<std::vector<InstancePlan>, store::Error>>
plan(store::Pool pool, BackfillArgs args, bool include_voice);

// `render_plan`: the plan as the subcommand prints it.
std::string render_plan(std::span<const InstancePlan> plans);

// A segment of a window: the rows `[start, end)`.
struct Segment {
  std::size_t start = 0;
  std::size_t end = 0;

  bool operator==(const Segment&) const = default;
};

// `segments`: a window cut into scan segments, oldest first, of at most `MAX_ROWS_PER_SCAN` rows.
// One that more rows follow ends after its last reply that a later row follows, so that it closes
// on the companion's answer and splits no rows that share a `sent_at`; without such a reply, after
// its last row that a later row follows. One timestamp longer than the cap is taken whole, as a
// live scan takes it, and the rest of that timestamp is passed over.
std::vector<Segment> segments(std::span<const store::repo::scan_state::BackfillRow> rows);

// `run`: scans the planned relationships, segment by segment, each under a claim of its own, so
// that a live scan waits for one segment at most. A relationship whose claim cannot be taken is
// left to the next run; a failed segment stops its relationship, and the next run starts with it.
// Runs on a strand.
boost::asio::awaitable<Tally> run(AppState state, std::vector<InstancePlan> plans);

} // namespace eros::server::backfill
