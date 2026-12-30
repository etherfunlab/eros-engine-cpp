// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/dreaming/scan.rs`, one relationship scan: the stretch of chat after the
// cursor, the model's memories, episode and journal moments, their rows, and the cursor. Every
// `ARC_FOLD_EVERY` episodes the same job rewrites the relationship's arc.

#include "app_state.hpp"

#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/episode.hpp"
#include "eros/store/repo/scan_state.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace eros::server::pipeline::dreaming {

// Rows one scan reads at most.
inline constexpr std::int64_t MAX_ROWS_PER_SCAN = 60;
// Written episodes that trigger an arc rewrite.
inline constexpr std::int32_t ARC_FOLD_EVERY = 4;

enum class ScanOutcome : std::uint8_t { Ok, Empty, Failed };

// Which run a segment belongs to.
enum class ScanMode : std::uint8_t {
  // The scanner proper: settles on the live cursor and the pending count.
  Live,
  // The operator's backfill of the history before the live cursor: settles on
  // `backfilled_through_at` alone.
  Backfill,
  // The same over a stretch whose memories are in the profile layer already: writes none.
  BackfillWithoutMemories,
};

// The stretch one scan reads: rows in `(after, bound]`, at most `MAX_ROWS_PER_SCAN`.
struct SegmentPlan {
  core::Timestamp after;
  core::Timestamp bound;
  ScanMode mode = ScanMode::Live;
};

// `scan_instance`: scans one relationship from its live cursor up to `bound`. The caller holds the
// claim, and every path settles it but a failed read of the state and an unconfigured
// `dreaming_scan`, which leave it to go stale. A `bound` at or behind the cursor only releases it.
// A scan that finds the claim gone writes nothing further and is `Empty`. Every scan the model
// answered, or failed to, leaves one event row. Runs on a strand.
boost::asio::awaitable<ScanOutcome> scan_instance(AppState state, core::Uuid instance_id,
                                                  core::Timestamp bound);

// `scan_segment`: scans one segment of the relationship `st` describes. A live segment settles as
// `scan_instance` says. A backfill one moves `backfilled_through_at` to its last row when it
// succeeds or reads nothing, settles nothing when it fails, and leaves the claim to its caller.
// Runs on a strand.
boost::asio::awaitable<ScanOutcome>
scan_segment(AppState state, store::repo::scan_state::ScanState st, SegmentPlan seg);

// `rewrite_arc`: folds the relationship's unfolded episodes into a new arc. The episode count
// restarts before the call, so that a scan during it starts no second rewrite. A rewrite that
// fails or is refused counts against the arc, and the third in a row folds the episodes without
// one. A relationship archived or erased during the call gets none. Runs on a strand.
boost::asio::awaitable<void> rewrite_arc(AppState state, core::Uuid instance_id);

// `drop_trailing_tie`: a read cut by the row cap may have split rows that share a `sent_at`, which
// the exclusive cursor would then pass over, so the rows that share the last one wait for the next
// scan. A segment of one timestamp throughout is kept.
void drop_trailing_tie(std::vector<store::repo::episode::ScanRow>& rows);

// `date_range`: `YYYY-MM-DD`, or two with an en dash between when they differ, in `tz`.
std::string date_range(core::Timestamp started, core::Timestamp ended, const core::tz::Zone& tz);

} // namespace eros::server::pipeline::dreaming
