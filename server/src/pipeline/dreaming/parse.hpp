// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/dreaming/parse.rs`: what a scan's answer says, the validation of its journal
// moments, and the guard of an arc rewrite.

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/episode.hpp"
#include "eros/store/repo/journal.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::pipeline::dreaming {

inline constexpr std::size_t OPENING_MAX_CHARS = 150;
inline constexpr std::size_t ARC_MAX_CHARS = 900;
// A rewrite shorter than this share of the previous arc is a collapse.
inline constexpr double ARC_SHRINK_FLOOR = 0.7;
// Shrink is only judged against a previous arc longer than this.
inline constexpr std::size_t ARC_SHRINK_MIN_PREVIOUS = 300;

// The journal kinds the model may write. `first_meet` and `tier_reached` are the engine's own.
inline constexpr std::array<std::string_view, 8> LLM_KINDS = {
    "confession", "first_intimacy", "conflict",    "reconciliation",
    "promise",    "gift",           "shared_plan", "user_shared_milestone",
};

struct MemoryCandidate {
  std::string content;
  std::string category;
  // Every other key the model wrote, as it wrote it; none without any.
  std::optional<core::Value> metadata;

  bool operator==(const MemoryCandidate&) const = default;
};

// One journal moment as the model wrote it, before validation.
struct JournalCandidate {
  std::string kind;
  std::optional<std::string> realm;
  std::string occurred_at;
  std::string summary;
  std::optional<std::string> source;
  std::optional<std::string> due;

  bool operator==(const JournalCandidate&) const = default;
};

struct ScanOutput {
  std::vector<MemoryCandidate> memories;
  std::optional<std::string> episode;
  std::vector<JournalCandidate> journal;
};

// `parse_scan_output`: none when the answer holds no JSON object. An answer that is JSON but no
// object, or no JSON, is read through its `{…}` block. An item that cannot be used is skipped.
std::optional<ScanOutput> parse_scan_output(std::string_view raw);

// `normalise_category`: one of the five categories of a memory, `fact` for any other text.
std::string normalise_category(std::string_view raw);

// `parse_date`: `NaiveDate::parse_from_str(s.trim(), "%Y-%m-%d")`. Months and days may be unpadded,
// white space may stand before a number, and a year with a sign may have any number of digits.
std::optional<core::NaiveDate> parse_date(std::string_view text);

// `validate_journal`: the candidates that survive, ready to embed and insert, each summary on one
// line. `rows` is the stretch the transcript was rendered from: a date must be the local date of
// one of them, and `#n` names `rows[n - 1]`.
std::vector<store::repo::journal::JournalInsert>
validate_journal(std::span<const JournalCandidate> candidates,
                 std::span<const store::repo::episode::ScanRow> rows, const core::tz::Zone& tz,
                 core::Uuid instance_id);

// An arc rewrite's answer, both texts trimmed; a blank opening is none.
struct ArcReply {
  std::optional<std::string> opening;
  std::string arc;

  bool operator==(const ArcReply&) const = default;
};

// `parse_arc_reply`: none when the answer holds no object or its `arc` is missing or blank.
std::optional<ArcReply> parse_arc_reply(std::string_view raw);

enum class ArcReject : std::uint8_t { TooLong, Shrunk, OpeningMissing, OpeningTooLong };

// The variant's name, as `{:?}` writes it.
std::string_view to_string(ArcReject reject);

// `arc_guard`: why a rewrite is refused, or none. In this order: the new arc over `ARC_MAX_CHARS`;
// a previous arc over `ARC_SHRINK_MIN_PREVIOUS` characters that the new one undercuts by
// `ARC_SHRINK_FLOOR`; and, on the first rewrite, a missing (blank) or over-long opening.
std::optional<ArcReject> arc_guard(std::optional<std::string_view> previous,
                                   std::string_view new_arc,
                                   std::optional<std::string_view> opening, bool first_rewrite);

} // namespace eros::server::pipeline::dreaming
