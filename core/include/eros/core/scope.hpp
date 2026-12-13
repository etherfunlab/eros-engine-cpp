// SPDX-License-Identifier: MIT
#pragma once

// Per-request injection scope flags (issue #40). These gate prompt *injection* only: post-process
// writes (insight extraction, memory writes, six-axis affinity eval) are unaffected.

#include "eros/core/affinity_fwd.hpp"
#include "eros/core/json.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>

namespace eros::core {

// How much of the user-global structured profile ("基础画像") to inject.
enum class InsightMode : std::uint8_t {
  Off,
  // Drop the intimate fields: love_values / relationship_history / interests / emotional_needs /
  // family / finance_status / kinks / mental_health.
  Neutral,
  Full,
};

// Caller-supplied memory injection scope. Default narrows today's behavior (the #40 mitigation).
// The default is `NeutralAndRelationship`, not the first enumerator: write `MemoryScope_default()`,
// never a value-initialised `MemoryScope`.
enum class MemoryScope : std::uint8_t {
  Full,
  NeutralAndRelationship,
  RelationshipOnly,
  NeutralOnly,
  InsightsOnly,
  None,
};

[[nodiscard]] constexpr MemoryScope MemoryScope_default() {
  return MemoryScope::NeutralAndRelationship;
}

// Resolve to `(insight mode, inject global memory X, inject relationship memory Y)`.
std::tuple<InsightMode, bool, bool> resolve(MemoryScope self);

void to_json(Json& j, MemoryScope value);
void from_json(const Json& j, MemoryScope& value);

// One of the eight intimate 基础画像 fields: the ones only `InsightMode::Full` renders.
enum class IntimateField : std::uint8_t {
  LoveValues,
  RelationshipHistory,
  Kinks,
  Interests,
  EmotionalNeeds,
  Family,
  FinanceStatus,
  MentalHealth,
};

inline constexpr std::array<IntimateField, 8> IntimateField_ALL{
    IntimateField::LoveValues,    IntimateField::RelationshipHistory, IntimateField::Kinks,
    IntimateField::Interests,     IntimateField::EmotionalNeeds,      IntimateField::Family,
    IntimateField::FinanceStatus, IntimateField::MentalHealth,
};

// The line this field reads and the lowest tier on it that lets the field into the prompt (spec
// 2026-10-27-affinity-gated-profile-recall §2.4). Each field reads its own line only, so
// friendship never unlocks romance-side knowledge.
std::pair<AffinityLine, std::uint8_t> threshold(IntimateField self);

// The field a profile-layer memory's `metadata.domain` label mirrors (spec §2.6). The label is
// prompt-owned, so it is matched trimmed and case-folded; anything else is unrouted (nullopt).
// `kink` and `mental_health` are the fact ledger's names for the same split.
std::optional<IntimateField> IntimateField_from_memory_domain(std::string_view domain);

// How much of the user's profile the relationship's affinity lets into the prompt (spec
// 2026-10-27-affinity-gated-profile-recall). Read side only, and always inside the caller's
// `MemoryScope`: the gate narrows, never widens. Built from the two line tiers of the (decayed)
// affinity.
struct RecallGate {
  std::uint8_t bond_tier;
  std::uint8_t chem_tier;

  // A relationship with no affinity yet: tier 1 on both lines.
  static const RecallGate STRANGER;

  static RecallGate from_affinity(const Affinity& a);

  [[nodiscard]] bool allows(IntimateField field) const;

  // Whether a profile-layer memory labelled `domain` may be recalled. Unrouted (or absent)
  // domains pass; the K ramp still applies.
  [[nodiscard]] bool allows_memory_domain(std::optional<std::string_view> domain) const;

  // The profile memory layer is recalled at all (higher tier >= 2).
  [[nodiscard]] bool recalls_profile_layer() const;

  // Profile-layer K from the site's constant `k`: none at tier 1, half (rounded up) at tier 2, all
  // of it from tier 3 (spec §2.5).
  [[nodiscard]] std::int32_t profile_k(std::int32_t k) const;

  // Relationship-layer K: shrinks at low tiers, never exceeds `k` (spec §2.7).
  [[nodiscard]] std::int32_t relationship_k(std::int32_t k) const;

  bool operator==(const RecallGate&) const = default;
};

inline constexpr RecallGate RecallGate::STRANGER{.bond_tier = 1, .chem_tier = 1};

enum class AffinityAxis : std::uint8_t {
  Warmth,
  Trust,
  Intrigue,
  Intimacy,
  Patience,
  Tension,
};

void to_json(Json& j, AffinityAxis value);
void from_json(const Json& j, AffinityAxis& value);

// Resolved set of affinity axes to inject. Default = `bond`.
struct AffinityScope {
  bool warmth = true;
  bool trust = false;
  bool intrigue = false;
  bool intimacy = true;
  bool patience = false;
  bool tension = true;

  static AffinityScope none();
  static AffinityScope full();
  // 朋友感: warmth + intimacy + tension.
  static AffinityScope bond();
  // 暧昧感: trust + intrigue + patience.
  static AffinityScope chemistry();
  static AffinityScope from_axes(std::span<const AffinityAxis> axes);

  // Any axis of the `bond()` half (warmth / intimacy / tension) active. The voice relationship line
  // injects at half granularity: these two helpers are its flattening rule.
  [[nodiscard]] bool any_bond_axis() const;
  // Any axis of the `chemistry()` half (trust / intrigue / patience) active.
  [[nodiscard]] bool any_chemistry_axis() const;
  [[nodiscard]] bool contains(AffinityAxis axis) const;
  [[nodiscard]] bool is_empty() const;

  // Number of axes that are active (0..=6). Used for observability tracing.
  [[nodiscard]] std::size_t active_count() const;

  // Composite length score per the #40 spec. nullopt when no axis is in scope (caller falls back
  // to the strictest tier, matching `affinity = None`).
  [[nodiscard]] std::optional<double> length_score(const Affinity& a) const;

  bool operator==(const AffinityScope&) const = default;
};

void to_json(Json& j, const AffinityScope& value);
void from_json(const Json& j, AffinityScope& value);

// Whether the caller's scope marks the pair as romantically compatible: at least one chemistry
// axis (trust / intrigue / patience) in scope. `memory_scope` plays no part: it says what is
// recalled for the pair, not whether romance is possible.
bool romance_compatible(AffinityScope affinity);

// A pair as the rules for what the user starts read it: what she wears in the water and in a
// towel, how far `fkk` undresses her, the passion gate (spec
// 2026-12-05-sauna-ladder-and-ask-wear-fkk-design.md §5).
struct PairRead {
  bool compatible;
  // The chemistry line's score, as read.
  double chemistry;

  // The chemistry tier, as read.
  [[nodiscard]] std::uint8_t tier() const;

  bool operator==(const PairRead&) const = default;
};

// The pair of `affinity` scope and `chemistry` score as what the user starts reads it: a pair that
// is not romance-compatible, with its chemistry in tier 5, reads as a compatible pair at the floor
// of tier 3; every other pair reads as it is. What she starts herself reads `romance_compatible`.
PairRead pair_read(AffinityScope affinity, double chemistry);

} // namespace eros::core
