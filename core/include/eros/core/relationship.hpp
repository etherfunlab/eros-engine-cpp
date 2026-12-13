// SPDX-License-Identifier: MIT
#pragma once

// Relationship status, the composed relation, and the rules that move them (spec
// 2026-11-23-affinity-50-design.md). Pure functions over the two lines and the judge's patience
// levels; storage and the turn pipeline live in the store and server crates.

#include "eros/core/affinity_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace eros::core {

// The settled conclusion about the pair, independent of the two lines. The wire keys are the
// snake_case variant names.
enum class RelationshipStatus : std::uint8_t {
  None,
  Dating,
  Partner,
  Peer,
  Fwb,
  Situationship,
  Engaged,
  Ex,
};

// Every status, in wire order.
inline constexpr std::array<RelationshipStatus, 8> RelationshipStatus_ALL{
    RelationshipStatus::None,    RelationshipStatus::Dating, RelationshipStatus::Partner,
    RelationshipStatus::Peer,    RelationshipStatus::Fwb,    RelationshipStatus::Situationship,
    RelationshipStatus::Engaged, RelationshipStatus::Ex,
};

std::string_view as_str(RelationshipStatus self);

std::optional<RelationshipStatus> RelationshipStatus_parse(std::string_view s);

// Whether a break-up can end this status.
bool is_breakable(RelationshipStatus self);

// Gender-neutral Chinese wording, read by the judge line for every status but `none` and by the
// prompt's status line for every status but `dating` and `engaged`, which take gendered nouns.
std::string_view zh(RelationshipStatus self);

void to_json(Json& j, RelationshipStatus value);
void from_json(const Json& j, RelationshipStatus& value);

// A session's status plus its cold-war flag. `cold_war_since` is the one carrier of the flag: a
// value means a cold war is on, since that instant.
struct Relationship {
  RelationshipStatus status = RelationshipStatus::None;
  std::optional<Timestamp> cold_war_since = std::nullopt;

  [[nodiscard]] bool cold_war() const;

  bool operator==(const Relationship&) const = default;
};

void to_json(Json& j, const Relationship& value);
void from_json(const Json& j, Relationship& value);

// The four asks that can change the status. Her three (`Confess`, `PartnerUp`, `BreakUp`) and the
// user's `Propose` / `BreakUp` share one transition table.
enum class StatusAsk : std::uint8_t { Confess, PartnerUp, Propose, BreakUp };

// Whether this ask can be made from `status` at all.
bool asked_from(StatusAsk self, RelationshipStatus status);

// The relationship after `ask` is answered, or nullopt when the ask cannot be made from
// `from.status`. A refused `BreakUp` starts a cold war at `now` unless one is already under way; an
// accepted one ends it.
std::optional<Relationship> settle(StatusAsk ask, Relationship from, bool accepted, Timestamp now);

// What the pair's two tiers add up to, in words that name no status.
struct ComposedRelation {
  std::string_view key;
  std::string_view zh;

  bool operator==(const ComposedRelation&) const = default;
};

// The composed relation for a pair of signed tiers. Tier -1 (and `0`) reads as tier 1; out-of-range
// tiers clamp to each line's ends. nullopt only at bond 1, chemistry 1.
std::optional<ComposedRelation> composed_relation(std::int8_t bond_tier, std::int8_t chem_tier);

// The ex relation for a pair of signed tiers. Tier -1 (and `0`) reads as tier 1; out-of-range tiers
// clamp to each line's ends.
ComposedRelation ex_relation(std::int8_t bond_tier, std::int8_t chem_tier);

// The name of the pair's relation at `status`: the ex relation while the status is `ex`, the
// composed relation at every other status.
std::optional<ComposedRelation> relation_name(RelationshipStatus status, std::int8_t bond_tier,
                                              std::int8_t chem_tier);

// The line with the higher tier leads; on equal tiers the higher score does, and an exact tie is
// bond's.
AffinityLine leading_line(const Affinity& a);

// The judge's lowest patience level (`patience_grade` runs 1..=3).
inline constexpr std::int16_t LOWEST_PATIENCE = 1;

// The newest judged turns the patience rules read, the widest of their windows: a cold war also
// starts on five lowest levels among this many.
inline constexpr std::size_t COLD_WAR_WINDOW = 7;

// A cold war starts: the newest three levels are all the lowest, or at least five of the newest
// seven are. `levels` are the judge's patience levels since the streak anchor, newest first.
bool cold_war_starts(std::span<const std::int16_t> levels);

// How many of the newest judged turns must all qualify before she confesses or offers a
// partnership, by `art_metadata.avoidant` (spec 2026-12-09-card-v1-6-1-design.md §4.2): five for an
// avoidant persona (`true`), two for an anxious one (`false`), three for a secure one (nullopt).
std::size_t status_ask_streak(std::optional<bool> avoidant);

// How many warm turns among the newest eight she proposes on, by `art_metadata.avoidant` (§4.2):
// seven, five or three.
std::size_t propose_hits(std::optional<bool> avoidant);

// How many of the newest levels must all be above the lowest for a cold war to end, by
// `art_metadata.avoidant` (§4.3): four, three or two.
std::size_t cold_war_end_streak(std::optional<bool> avoidant);

// A cold war ends: the newest `cold_war_end_streak` levels are all above the lowest.
bool cold_war_ends(std::span<const std::int16_t> levels, std::optional<bool> avoidant);

// She asks to break up: the newest three levels are all the lowest.
bool wants_break_up(std::span<const std::int16_t> levels);

// Whether her `sleep` ask means sex rather than falling asleep side by side: a couple's status
// always does, a bare partner's only at chemistry tier 4+.
bool sleep_ask_is_sex(RelationshipStatus status, std::uint8_t chem_tier);

} // namespace eros::core
