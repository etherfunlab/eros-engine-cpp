// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/activity.rs`: which session holds a turn's relationship state, whether a
// send may go ahead, and settling a date: one call to the activity judge over the sub-session,
// then, in one transaction, its verdict folded into the parent's affinity, the date's episode, and
// its journal rows. The activity's claim keeps a second caller out.

#include "app_state.hpp"
#include "error.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/affinity_fwd.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/activity.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::pipeline::activity {

// A settlement claim older than this belongs to a caller presumed gone, and the next caller takes
// it over. Well above the judge's timeout.
inline constexpr std::int64_t SETTLE_CLAIM_STALE_SECS = 120;
// The longest the judge's call may take; past it the date settles as with a failed call.
inline constexpr std::chrono::seconds ACTIVITY_JUDGE_TIMEOUT{45};
// The newest rows of the sub-session the judge reads.
inline constexpr std::int64_t ACTIVITY_TRANSCRIPT_ROWS = 120;

// `DateMoment`: one milestone the judge read in a date.
struct DateMoment {
  std::string kind;
  std::string summary;
  std::optional<core::NaiveDate> due_on;

  bool operator==(const DateMoment&) const = default;
};

// `DateVerdict`: the judge's reply, its three parts read independently. The default is what a
// failed call leaves: no movement, no episode, no moments.
struct DateVerdict {
  core::AxisGrades grades;
  core::EndpointLevelReads levels;
  std::string reason;
  std::optional<std::string> episode;
  std::vector<DateMoment> moments;

  bool operator==(const DateVerdict&) const = default;
};

// `parse_date_verdict`: the grades, levels and reason as `parse_affinity_eval` reads them, so a
// malformed one rejects all three. The episode is none when it is missing, blank or longer than
// `EPISODE_MAX_CHARS`. A moment is dropped alone, when its kind is `gift` or none the scan may
// write, or when its summary on one line is empty or longer than `JOURNAL_SUMMARY_MAX_CHARS`; only
// a `promise` and a `shared_plan` keep a `due_on`, and only one that is a date.
DateVerdict parse_date_verdict(std::string_view raw);

// Where a turn's relationship state lives: the parent session for a date's sub-session, with the
// date played in it; any other session itself.
struct TurnSession {
  core::Uuid relationship;
  std::optional<store::repo::activity::ActivityRecord> activity;
};

boost::asio::awaitable<std::expected<TurnSession, store::Error>>
turn_session(store::Pool pool, core::Uuid session_id);

// `ended`: 409 `activity_ended`, the answer of a date's own session once its clock is out.
AppError ended();

// Whether a send may go ahead, checked before it writes anything. A retry of a stored send always
// may; a date's own session takes sends while the date runs, and nothing else is sent while a date
// of the instance does. An invitation also needs a genome persona and no unanswered life choice. A
// date whose clock ran out is settled first, and the settlement's error passes through.
boost::asio::awaitable<std::expected<void, AppError>>
admit_send(AppState state, store::repo::chat::ChatSession session, core::Uuid instance_id,
           std::string client_msg_id, std::optional<core::UserAction> action, bool byoc,
           core::Timestamp now);

// `Settlement`: a settled date. `affinity` is the parent's after it, none when the parent has no
// row; `deltas` is what its event committed, none when it wrote none.
struct Settlement {
  store::repo::activity::ActivityRecord activity;
  std::optional<core::Affinity> affinity;
  std::optional<store::repo::affinity::EventDeltas> deltas;
};

// `settle`: settle the date once, at `now`. 409 `activity_settling` while another caller holds its
// claim; a settled date gives its stored result. A date with no substantive turn, or whose parent
// is archived or erased, is marked settled and nothing else is written.
//
// The settlement runs in a task of its own, so a cancelled caller, which throws
// `operation_aborted`, does not end it with the claim held. An error past the claim gives the claim
// back. Runs on a strand.
boost::asio::awaitable<std::expected<Settlement, AppError>>
settle(AppState state, core::Uuid activity_id, core::Timestamp now);

} // namespace eros::server::pipeline::activity
