// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `relationship_context.rs`, its context and rendering: the arc, the latest episodes and
// the journal moments of one persona instance, rendered into the relationship part of
// `[shared_memories]`. Loading the context from the store is the pipeline's.

#include "eros/core/tz.hpp"
#include "eros/store/repo/arc.hpp"
#include "eros/store/repo/episode.hpp"
#include "eros/store/repo/journal.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace eros::server::relationship_context {

// Characters the relationship part of `[shared_memories]` may take.
inline constexpr std::size_t SHARED_MEMORIES_BUDGET_CHARS = 1'200;
// Episodes rendered per turn, the newest by `ended_at`.
inline constexpr std::int64_t RECENT_EPISODES = 3;
// Journal rows recalled per turn by cosine over the turn's query embedding.
inline constexpr std::int32_t JOURNAL_RECALL_K = 2;

// Everything the relationship layer adds to a 1:1 turn beyond raw recall.
struct RelationshipContext {
  std::optional<store::repo::arc::ArcRow> arc;
  // Oldest first.
  std::vector<store::repo::episode::EpisodeRow> episodes;
  // Nearest first.
  std::vector<store::repo::journal::JournalRow> journal_hits;
  // The real-world rows that come back around, for the anniversary line.
  std::vector<store::repo::journal::JournalRow> recurring;
};

// The relationship part of `[shared_memories]`: the arc paragraph (`{opening}\n{arc}`), one
// `- {date}：{summary}` line per episode (oldest first, dated by `started_at` in `date_tz`), the
// journal hits (`（扮演）` marks a roleplay row), then the raw recalled rows as `- {raw}`, one
// per line. Over `budget` characters, episodes go oldest first, then raw rows last first, then
// journal rows last first; the arc paragraph always stays. nullopt when the context adds nothing of
// its own (no context, or one with no arc row, episode or journal hit).
std::optional<std::string> render_shared_memories(const RelationshipContext* ctx,
                                                  std::span<const std::string> raw,
                                                  const core::tz::Zone& date_tz,
                                                  std::size_t budget);

} // namespace eros::server::relationship_context
