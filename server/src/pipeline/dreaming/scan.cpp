// SPDX-License-Identifier: MIT
#include "pipeline/dreaming/scan.hpp"

#include "app_state.hpp"
#include "log.hpp"
#include "pipeline/dreaming.hpp"
#include "pipeline/dreaming/parse.hpp"
#include "pipeline/dreaming/render.hpp"
#include "pipeline/signals.hpp"
#include "prompt/arc.hpp"

#include "eros/core/debug_str.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/embedding.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/arc.hpp"
#include "eros/store/repo/episode.hpp"
#include "eros/store/repo/journal.hpp"
#include "eros/store/repo/memory.hpp"
#include "eros/store/repo/persona.hpp"
#include "eros/store/repo/scan_event.hpp"
#include "eros/store/repo/scan_state.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline::dreaming {

namespace {

namespace asio = boost::asio;
namespace arc = store::repo::arc;
namespace episode = store::repo::episode;
namespace journal = store::repo::journal;
namespace memory = store::repo::memory;
namespace scan_event = store::repo::scan_event;
namespace scan_state = store::repo::scan_state;
using episode::ScanRow;
using llm::model_config::ARC_REWRITE_TASK;
using llm::model_config::DREAMING_SCAN_TASK;
using llm::openrouter::ChatRequest;
using scan_event::ScanEventInsert;
using scan_state::ScanState;

constexpr std::string_view TARGET = "eros_engine_cpp::pipeline::dreaming::scan";

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
std::once_flag SCAN_UNCONFIGURED;
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
std::once_flag ARC_UNCONFIGURED;

void warn(core::Uuid instance_id, std::string_view what, std::string_view error) {
  log::warn(TARGET, std::format("{}: {} instance_id={}", what, error, instance_id.to_string()));
}

void warn(core::Uuid instance_id, std::string_view what, const store::Error& error) {
  warn(instance_id, what, store::to_string(error));
}

// `Option<Uuid>` and `Option<String>` as `{:?}` writes them.
std::string debug(const std::optional<core::Uuid>& id) {
  return id ? std::format("Some({})", id->to_string()) : "None";
}
std::string debug(const std::optional<std::string>& text) {
  return text ? std::format("Some({})", core::json::debug_str(*text)) : "None";
}

// chrono's Display of a `DateTime<Utc>`.
std::string shown(core::Timestamp at) {
  std::string text = core::format_rfc3339(at);
  text.replace(text.find('T'), 1, " ");
  text.replace(text.size() - 1, 1, " UTC");
  return text;
}

// `state_tz`: UTC when the state has no zone, or one that cannot be read.
core::tz::Zone state_tz(const ScanState& st) {
  if (st.user_timezone) {
    if (auto zone = core::tz::Zone::from_name(*st.user_timezone)) {
      return *zone;
    }
  }
  return core::tz::Zone::from_name("UTC").value();
}

// A segment under way: what each of its ends settles, and the event row it leaves.
struct Scan {
  AppState state;
  ScanState st;
  SegmentPlan seg;
  // The last row read, and the user rows up to it.
  core::Timestamp through;
  std::int32_t covered = 0;
  ScanEventInsert event;

  [[nodiscard]] bool live() const { return seg.mode == ScanMode::Live; }
};

// Appends an event row. One that is lost is only logged: it must not undo what it describes.
asio::awaitable<void> record_event(store::Pool pool, ScanEventInsert event) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto written = co_await scan_event::record(pool, event);
  if (!written) {
    log::warn(TARGET,
              std::format("relationship scan event persist failed: {} instance_id={} "
                          "kind={} status={}",
                          store::to_string(written.error()), debug(event.instance_id),
                          core::json::debug_str(event.kind), core::json::debug_str(event.status)));
  }
}

// `record_scan_event`: with a warning for a scan a fallback served, whatever its status.
asio::awaitable<void> record_scan_event(store::Pool pool, ScanEventInsert event) {
  if (event.served_fallback) {
    log::warn(TARGET, std::format("dreaming scan served by a fallback hop instance_id={} status={} "
                                  "served_hop={} journal_written={}",
                                  debug(event.instance_id), core::json::debug_str(event.status),
                                  debug(event.model), event.journal_written));
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await record_event(std::move(pool), std::move(event));
}

// `discard`: the claim went away after the call. What was not written yet is dropped, and the paid
// call still leaves an `empty` row. A live scan has nothing left to do; a backfill stops there, and
// the next run reads the segment again.
asio::awaitable<ScanOutcome> discard(Scan scan, std::string why) {
  log::info(TARGET, std::format("dreaming scan: {}, scan discarded instance_id={}", why,
                                debug(scan.event.instance_id)));
  scan.event.status = "empty";
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await record_scan_event(scan.state.pool, scan.event);
  co_return scan.live() ? ScanOutcome::Empty : ScanOutcome::Failed;
}

// `release_failed`: releases a failed scan's claim with one idle period of back-off. The failure
// that strikes out moves the cursor to `cursor_to` instead.
asio::awaitable<void> release_failed(store::Pool pool, ScanState st, core::Timestamp cursor_to,
                                     std::int32_t covered) {
  if (st.scan_failures + 1 >= scan_state::MAX_SCAN_FAILURES && cursor_to > st.scanned_through_at) {
    log::warn(TARGET, std::format("dreaming scan failed {} times in a row: skipping the span "
                                  "instance_id={} cursor_to={}",
                                  scan_state::MAX_SCAN_FAILURES, st.instance_id.to_string(),
                                  shown(cursor_to)));
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto released =
      co_await scan_state::finish_scan_failed(pool, st.instance_id, cursor_to, covered);
  if (!released) {
    warn(st.instance_id, "dreaming scan: releasing the claim failed", released.error());
  }
}

// `fail_scan`: the scan failed after its model call. A live one backs off; a backfill segment
// settles nothing, so that the next run reads it again. Nothing is written past this point.
asio::awaitable<ScanOutcome> fail_scan(Scan scan) {
  if (scan.live()) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await release_failed(scan.state.pool, scan.st, scan.through, scan.covered);
  }
  co_await record_scan_event(scan.state.pool, scan.event);
  co_return ScanOutcome::Failed;
}

// `settle_empty`: settles a segment that needed no call. A live scan clears the whole pending
// count: the turns it counted cannot be read, and would claim the relationship on every tick. A
// backfill that could not move its mark reports `Failed`, so that its run does not pass over the
// segment.
asio::awaitable<ScanOutcome> settle_empty(store::Pool pool, ScanState st, ScanMode mode,
                                          core::Timestamp through) {
  const core::Uuid instance_id = st.instance_id;
  if (mode == ScanMode::Live) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto settled =
        co_await scan_state::finish_scan_ok(pool, instance_id, through, st.pending_turns);
    if (!settled) {
      warn(instance_id, "dreaming scan: cursor write failed", settled.error());
    }
    co_return ScanOutcome::Empty;
  }
  const auto moved = co_await scan_state::set_backfilled_through(pool, instance_id, through);
  if (!moved) {
    warn(instance_id, "dreaming scan: cursor write failed", moved.error());
    co_return ScanOutcome::Failed;
  }
  if (!*moved) {
    log::info(TARGET, std::format("backfill: claim gone before the mark moved instance_id={}",
                                  instance_id.to_string()));
    co_return ScanOutcome::Failed;
  }
  co_return ScanOutcome::Empty;
}

// `embed_all`: one vector per text from one call, in order; no call for no texts. None when the
// call fails or answers with a different count.
asio::awaitable<std::optional<std::vector<std::vector<float>>>>
embed_all(AppState state, core::Uuid instance_id, std::vector<std::string> texts) {
  if (texts.empty()) {
    co_return std::vector<std::vector<float>>{};
  }
  const std::size_t count = texts.size();
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto vectors = co_await state.embed->embed_documents(std::move(texts));
  if (!vectors) {
    log::warn(TARGET, std::format("dreaming scan: embed failed: {} instance_id={} texts={}",
                                  to_string(vectors.error()), instance_id.to_string(), count));
    co_return std::nullopt;
  }
  if (vectors->size() != count) {
    log::warn(TARGET, std::format("dreaming scan: embed returned a different count instance_id={} "
                                  "texts={} vectors={}",
                                  instance_id.to_string(), count, vectors->size()));
    co_return std::nullopt;
  }
  co_return std::move(*vectors);
}

// `resolved`'s parameters for a call of the scanner's.
template <class Resolved> ChatRequest request_for(std::string_view task, const Resolved& resolved) {
  ChatRequest request;
  request.model = resolved.model;
  request.fallback_model = resolved.fallback_model;
  request.temperature = static_cast<float>(resolved.temperature);
  request.max_tokens = resolved.max_tokens;
  request.sampling = resolved.sampling;
  request.user = SYSTEM_AUDIT_USER;
  request.task = task;
  return request;
}

// Records the generation of an answered call and puts what served it in the event.
asio::awaitable<ScanEventInsert> served(store::Pool pool, ScanEventInsert event, std::string task,
                                        std::optional<core::Uuid> session_id,
                                        std::string configured,
                                        llm::openrouter::ChatResponse response) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  event.generation_id =
      co_await record_generation(pool, GenerationRecord{
                                           .task = std::move(task),
                                           .session_id = session_id,
                                           .generation_id = response.generation_id,
                                           .model = response.model,
                                           .served_model = response.model,
                                           .usage = response.usage,
                                       });
  event.served_fallback = response.served_hop && *response.served_hop != configured;
  event.model = std::move(response.served_hop);
  co_return event;
}

// A memory to write: its candidate, the content trimmed.
using Memories = std::vector<MemoryCandidate>;

// `write_memories`: the profile memories of a scan, filed on `session_id` under `owner`, each with
// the vector at its place. How many were written.
asio::awaitable<std::int32_t> write_memories(store::Pool pool, core::Uuid instance_id,
                                             core::Uuid session_id, core::Uuid owner,
                                             Memories memories,
                                             std::vector<std::vector<float>> vectors) {
  std::int32_t written = 0;
  for (std::size_t i = 0; i < memories.size(); ++i) {
    MemoryCandidate& one = memories[i];
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto done = co_await memory::upsert(
        pool, memory::MemoryLayer::Profile, session_id, owner, std::nullopt, std::move(one.content),
        std::move(vectors[i]), normalise_category(one.category), std::move(one.metadata));
    if (done) {
      ++written;
    } else {
      warn(instance_id, "dreaming scan: memory write failed", done.error());
    }
  }
  co_return written;
}

// The scan from its parsed answer on: the vectors, the claim, the rows, the cursor.
asio::awaitable<ScanOutcome> write_scan(Scan scan, std::vector<ScanRow> rows, ScanOutput out) {
  const store::Pool pool = scan.state.pool;
  const core::Uuid instance_id = scan.st.instance_id;
  const ScanRow& first = rows.front();
  const ScanRow& last = rows.back();

  // Everything the writes need from outside the database comes first, so that the claim check and
  // the writes it guards are only round trips to the database apart. An owner read or an embedding
  // call that fails fails the scan: settling past it would drop what the segment yielded for good.
  std::optional<core::Uuid> owner;
  if (scan.seg.mode != ScanMode::BackfillWithoutMemories && !out.memories.empty()) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto found = co_await store::repo::persona::instance_owner(pool, instance_id);
    if (!found) {
      warn(instance_id, "dreaming scan: owner read failed", found.error());
      co_return co_await fail_scan(std::move(scan));
    }
    owner = *found;
  }
  Memories memories;
  if (owner) {
    for (MemoryCandidate& candidate : out.memories) {
      candidate.content = std::string(core::trim(candidate.content));
      if (!candidate.content.empty()) {
        memories.push_back(std::move(candidate));
      }
    }
  }
  auto moments = validate_journal(out.journal, rows, state_tz(scan.st), instance_id);
  std::vector<std::string> texts;
  for (const MemoryCandidate& one : memories) {
    texts.push_back(one.content);
  }
  for (const journal::JournalInsert& moment : moments) {
    texts.push_back(moment.summary);
  }
  auto vectors = co_await embed_all(scan.state, instance_id, std::move(texts));
  if (!vectors) {
    co_return co_await fail_scan(std::move(scan));
  }
  for (std::size_t i = 0; i < moments.size(); ++i) {
    moments[i].embedding = std::move((*vectors)[memories.size() + i]);
  }
  vectors->resize(memories.size());

  // Profile memories have no claim guard of their own, so the claim is checked before anything is
  // written, and the episode, which is guarded, goes in ahead of them.
  const auto held = co_await scan_state::refresh_claim(pool, instance_id);
  if (!held) {
    // Left to go stale: the segment is read again.
    warn(instance_id, "dreaming scan: claim check failed", held.error());
    co_await record_scan_event(pool, scan.event);
    co_return ScanOutcome::Failed;
  }
  if (!*held) {
    co_return co_await discard(std::move(scan), "claim gone before the writes");
  }
  if (out.episode) {
    const auto inserted =
        co_await episode::insert_if_claimed(pool, episode::EpisodeInsert{
                                                      .instance_id = instance_id,
                                                      .summary = std::move(*out.episode),
                                                      .started_at = first.sent_at,
                                                      .ended_at = last.sent_at,
                                                      .first_message_id = first.message_id,
                                                      .last_message_id = last.message_id,
                                                      .generation_id = scan.event.generation_id,
                                                  });
    if (!inserted) {
      warn(instance_id, "dreaming scan: episode write failed", inserted.error());
      co_return co_await fail_scan(std::move(scan));
    }
    if (!*inserted) {
      co_return co_await discard(std::move(scan), "claim gone before the episode write");
    }
    scan.event.episode_written = true;
  }
  if (owner) {
    scan.event.memories_written = co_await write_memories(
        pool, instance_id, last.session_id, *owner, std::move(memories), std::move(*vectors));
  }
  for (journal::JournalInsert& moment : moments) {
    const auto inserted = co_await journal::insert_if_claimed(pool, std::move(moment));
    if (!inserted) {
      warn(instance_id, "dreaming scan: journal write failed", inserted.error());
    } else if (*inserted) {
      ++scan.event.journal_written;
    }
  }

  std::expected<bool, store::Error> settled;
  if (scan.live()) {
    settled = co_await scan_state::finish_scan_ok(pool, instance_id, scan.through, scan.covered);
  } else {
    settled = co_await scan_state::set_backfilled_through(pool, instance_id, scan.through);
  }
  if (!settled) {
    // The claim goes stale and the segment is read again.
    warn(instance_id, "dreaming scan: cursor write failed", settled.error());
    co_await record_scan_event(pool, scan.event);
    co_return ScanOutcome::Failed;
  }
  if (!*settled) {
    co_return co_await discard(std::move(scan), "claim gone before the cursor moved");
  }
  const bool wrote_any = scan.event.memories_written > 0 || scan.event.episode_written ||
                         scan.event.journal_written > 0;
  scan.event.status = wrote_any ? "ok" : "empty";
  co_await record_scan_event(pool, scan.event);

  if (scan.event.episode_written) {
    const auto waiting = co_await scan_state::bump_episodes(pool, instance_id);
    if (!waiting) {
      warn(instance_id, "dreaming scan: episode count failed", waiting.error());
    } else if (*waiting >= ARC_FOLD_EVERY) {
      co_await rewrite_arc(scan.state, instance_id);
    }
  }
  co_return wrote_any ? ScanOutcome::Ok : ScanOutcome::Empty;
}

// What an arc rewrite reads.
struct ArcInputs {
  std::optional<ScanState> st;
  std::optional<arc::ArcRow> arc;
  std::vector<episode::EpisodeRow> episodes;
};

asio::awaitable<std::expected<ArcInputs, store::Error>> arc_inputs(store::Pool pool,
                                                                   core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto st = co_await scan_state::load(pool, instance_id);
  if (!st) {
    co_return std::unexpected(std::move(st.error()));
  }
  auto stored = co_await arc::load(pool, instance_id);
  if (!stored) {
    co_return std::unexpected(std::move(stored.error()));
  }
  auto episodes = co_await episode::unfolded(pool, instance_id);
  if (!episodes) {
    co_return std::unexpected(std::move(episodes.error()));
  }
  co_return ArcInputs{
      .st = std::move(*st),
      .arc = std::move(*stored),
      .episodes = std::move(*episodes),
  };
}

// Guards an arc rewrite's answer and stores it. The event's status.
asio::awaitable<std::string> store_arc(store::Pool pool, core::Uuid instance_id, std::string raw,
                                       std::optional<std::string> previous,
                                       core::Timestamp folded_through,
                                       std::optional<std::string> generation_id) {
  auto reply = parse_arc_reply(raw);
  if (!reply) {
    co_return "parse_error";
  }
  const bool first_rewrite = !previous;
  if (const auto reject = arc_guard(previous, reply->arc, reply->opening, first_rewrite)) {
    log::warn(TARGET, std::format("arc rewrite rejected instance_id={} reject={}",
                                  instance_id.to_string(), to_string(*reject)));
    co_return "rejected";
  }
  if (!first_rewrite) {
    reply->opening.reset();
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto written = co_await arc::replace_if_live(pool, instance_id, std::move(reply->opening),
                                                     std::move(reply->arc), folded_through,
                                                     std::move(generation_id));
  if (!written) {
    warn(instance_id, "arc rewrite: arc write failed", written.error());
    co_return "failed";
  }
  if (!*written) {
    log::debug(TARGET, std::format("arc rewrite: relationship gone, arc not written instance_id={}",
                                   instance_id.to_string()));
    co_return "empty";
  }
  co_return "ok";
}

asio::awaitable<void> mark_folded(store::Pool pool, core::Uuid instance_id,
                                  std::vector<core::Uuid> ids) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto folded = co_await episode::mark_folded(pool, std::move(ids));
  if (!folded) {
    warn(instance_id, "arc rewrite: folding episodes failed", folded.error());
  }
}

} // namespace

asio::awaitable<ScanOutcome> scan_instance(AppState state, core::Uuid instance_id,
                                           core::Timestamp bound) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto st = co_await scan_state::load(state.pool, instance_id);
  if (!st) {
    warn(instance_id, "dreaming scan: state read failed", st.error());
    co_return ScanOutcome::Failed;
  }
  if (!*st) {
    co_return ScanOutcome::Empty;
  }
  const core::Timestamp cursor = (*st)->scanned_through_at;
  if (bound <= cursor) {
    const auto released = co_await scan_state::release_claim(state.pool, instance_id);
    if (!released) {
      warn(instance_id, "dreaming scan: releasing the claim failed", released.error());
    }
    co_return ScanOutcome::Empty;
  }
  co_return co_await scan_segment(
      state, std::move(**st), SegmentPlan{.after = cursor, .bound = bound, .mode = ScanMode::Live});
}

asio::awaitable<ScanOutcome> scan_segment(AppState state, ScanState st, SegmentPlan seg) {
  const core::Uuid instance_id = st.instance_id;
  const bool live = seg.mode == ScanMode::Live;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto rows =
      co_await episode::read_segment(state.pool, instance_id, seg.after, seg.bound,
                                     !state.config->dreaming_voice_disabled, MAX_ROWS_PER_SCAN);
  if (!rows) {
    warn(instance_id, "dreaming scan: segment read failed", rows.error());
    // Released at the cursor it has, so that even a third failure skips nothing unread.
    if (live) {
      const core::Timestamp cursor = st.scanned_through_at;
      co_await release_failed(state.pool, std::move(st), cursor, 0);
    }
    co_return ScanOutcome::Failed;
  }
  if (live && std::cmp_equal(rows->size(), MAX_ROWS_PER_SCAN)) {
    drop_trailing_tie(*rows);
  }
  if (rows->empty()) {
    co_return co_await settle_empty(state.pool, std::move(st), seg.mode, seg.bound);
  }
  const core::Timestamp through = rows->back().sent_at;
  std::string transcript;
  for (const std::string& line : render_transcript(*rows, state_tz(st))) {
    if (!transcript.empty()) {
      transcript += '\n';
    }
    transcript += line;
  }
  if (transcript.empty()) {
    co_return co_await settle_empty(state.pool, std::move(st), seg.mode, through);
  }

  const auto resolved = state.model_config->resolve_dreaming_scan();
  if (!resolved) {
    std::call_once(SCAN_UNCONFIGURED, [] {
      log::warn(TARGET, "dreaming_scan is not configured: relationship scans fail without a call");
    });
    co_return ScanOutcome::Failed;
  }
  ChatRequest request = request_for(DREAMING_SCAN_TASK, *resolved);
  request.messages.push_back({.role = "system", .content = resolved->extract_prompt});
  request.messages.push_back({.role = "user", .content = std::move(transcript)});
  Scan scan{
      .state = state,
      .st = std::move(st),
      .seg = seg,
      .through = through,
      .covered = static_cast<std::int32_t>(std::ranges::count(*rows, "user", &ScanRow::role)),
      .event =
          ScanEventInsert{
              .instance_id = instance_id,
              .kind = live ? "scan" : "backfill",
              .status = "failed",
              .rows_covered = static_cast<std::int32_t>(rows->size()),
          },
  };
  auto response = co_await state.openrouter->execute(std::move(request));
  if (!response) {
    warn(instance_id, "dreaming scan: LLM call failed", to_string(response.error()));
    co_return co_await fail_scan(std::move(scan));
  }
  const std::string reply = std::move(response->reply);
  scan.event = co_await served(state.pool, std::move(scan.event), std::string(DREAMING_SCAN_TASK),
                               rows->back().session_id, resolved->model, std::move(*response));
  auto out = parse_scan_output(reply);
  if (!out) {
    log::warn(TARGET, std::format("dreaming scan: reply holds no JSON object instance_id={}",
                                  instance_id.to_string()));
    scan.event.status = "parse_error";
    co_return co_await fail_scan(std::move(scan));
  }
  co_return co_await write_scan(std::move(scan), std::move(*rows), std::move(*out));
}

asio::awaitable<void> rewrite_arc(AppState state, core::Uuid instance_id) {
  const auto resolved = state.model_config->resolve_arc_rewrite();
  if (!resolved) {
    std::call_once(ARC_UNCONFIGURED, [] {
      log::warn(TARGET, "arc_rewrite is not configured: episodes stay unfolded");
    });
    co_return;
  }
  const store::Pool pool = state.pool;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto inputs = co_await arc_inputs(pool, instance_id);
  if (!inputs) {
    warn(instance_id, "arc rewrite: input read failed", inputs.error());
    co_return;
  }
  // A state row that is gone is an erased relationship: there is nothing to fold.
  if (!inputs->st || inputs->episodes.empty()) {
    co_return;
  }
  const auto reserved = co_await scan_state::reserve_fold(pool, instance_id);
  if (!reserved) {
    warn(instance_id, "arc rewrite: reserving the fold failed", reserved.error());
    co_return;
  }
  const core::tz::Zone tz = state_tz(*inputs->st);
  core::Timestamp folded_through = inputs->episodes.front().ended_at;
  std::vector<core::Uuid> ids;
  std::vector<std::pair<std::string, std::string>> dated;
  for (const episode::EpisodeRow& one : inputs->episodes) {
    folded_through = std::max(folded_through, one.ended_at);
    ids.push_back(one.id);
    dated.emplace_back(date_range(one.started_at, one.ended_at, tz), one.summary);
  }
  std::optional<std::string> opening;
  std::optional<std::string> previous;
  if (inputs->arc) {
    opening = inputs->arc->opening;
    previous = inputs->arc->arc;
  }
  ChatRequest request = request_for(ARC_REWRITE_TASK, *resolved);
  request.messages.push_back(
      {.role = "system", .content = std::string(prompt::arc_rewrite_prompt())});
  request.messages.push_back(
      {.role = "user", .content = prompt::arc_rewrite_user_message(opening, previous, dated)});

  ScanEventInsert event{.instance_id = instance_id, .kind = "arc", .status = "failed"};
  auto response = co_await state.openrouter->execute(std::move(request));
  if (!response) {
    warn(instance_id, "arc rewrite: LLM call failed", to_string(response.error()));
  } else {
    std::string reply = std::move(response->reply);
    event = co_await served(pool, std::move(event), std::string(ARC_REWRITE_TASK), std::nullopt,
                            resolved->model, std::move(*response));
    event.status = co_await store_arc(pool, instance_id, std::move(reply), std::move(previous),
                                      folded_through, event.generation_id);
  }

  if (event.status == "ok") {
    co_await mark_folded(pool, instance_id, std::move(ids));
    const auto reset = co_await scan_state::fold_episodes(pool, instance_id);
    if (!reset) {
      warn(instance_id, "arc rewrite: resetting arc counters failed", reset.error());
    }
  } else if (event.status != "empty") {
    // An `empty` one has no relationship left to count for.
    const auto failures = co_await scan_state::arc_failed(pool, instance_id);
    if (!failures) {
      warn(instance_id, "arc rewrite: failure count failed", failures.error());
    } else if (*failures >= scan_state::MAX_ARC_FAILURES) {
      log::warn(TARGET,
                std::format("arc rewrite failed {} times in a row: pending episodes folded "
                            "without a new arc instance_id={} episodes={}",
                            scan_state::MAX_ARC_FAILURES, instance_id.to_string(), ids.size()));
      co_await mark_folded(pool, instance_id, std::move(ids));
    }
  }
  co_await record_event(pool, std::move(event));
}

void drop_trailing_tie(std::vector<ScanRow>& rows) {
  std::size_t keep = rows.size();
  while (keep > 0 && rows[keep - 1].sent_at == rows.back().sent_at) {
    --keep;
  }
  if (keep > 0) {
    rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(keep), rows.end());
  }
}

std::string date_range(core::Timestamp started, core::Timestamp ended, const core::tz::Zone& tz) {
  const std::string from = tz.local_date(started).to_string();
  const std::string to = tz.local_date(ended).to_string();
  return from == to ? from : from + "–" + to;
}

} // namespace eros::server::pipeline::dreaming
