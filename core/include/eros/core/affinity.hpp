// SPDX-License-Identifier: MIT
#pragma once

// The affinity state of a session: six axes, the two lines folded from four of them, the tier
// ladder, and the write-side pipeline that turns the judge's grades into committed deltas.

#include "eros/core/affinity_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace eros::core {

namespace detail {

// Lower bounds of the tiers under tier 1, mirroring the cuts above it: tier -1 = [NEG1_LO, 0),
// -2 = [NEG2_LO, NEG1_LO), -3 = [BOND_FLOOR, NEG2_LO) (spec 2026-12-08-affinity-51-design.md §4.1).
inline constexpr double NEG1_LO = -0.15;
inline constexpr double NEG2_LO = -0.35;

} // namespace detail

// The lowest the bond line and its two axes (trust, intrigue) can go: the floor of tier -3.
inline constexpr double BOND_FLOOR = -0.62;
// The lowest the chemistry line and its two axes (intimacy, tension) can go: the floor of tier -2,
// which chemistry closes at.
inline constexpr double CHEM_FLOOR = detail::NEG2_LO;

// Where an accepted break-up lands both chemistry axes: the middle of tier -1 (spec
// 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md §2).
inline constexpr double BREAK_UP_CHEMISTRY = detail::NEG1_LO / 2.0;

// Boost at a counterpart score of 1.0. With base(3) = 2/3, a full judge level times a full
// counterpart line lands exactly at 1.0: a structural commitment, so a code constant rather than a
// knob (the pivot is `TIER2_HI` for the same reason: the boost turns positive the moment the
// counterpart line enters tier 3).
inline constexpr double ENDPOINT_BOOST_MAX = 1.5;

struct AffinityDeltas {
  double warmth = 0.0;
  double trust = 0.0;
  double intrigue = 0.0;
  double intimacy = 0.0;
  double patience = 0.0;
  double tension = 0.0;

  bool operator==(const AffinityDeltas&) const = default;
};

void to_json(Json& j, const AffinityDeltas& value);
void from_json(const Json& j, AffinityDeltas& value);

// The judge's absolute endpoint levels for one turn. nullopt = the judge omitted the field or the
// eval was skipped: hold the stored level.
struct EndpointLevelReads {
  std::optional<std::int16_t> warmth = std::nullopt;
  std::optional<std::int16_t> patience = std::nullopt;

  bool operator==(const EndpointLevelReads&) const = default;
};

// Tuning knobs for the 4.0 pipeline, env-driven server-side.
struct AffinityTuning {
  // Raw score per grade step on the bond axes (`AFFINITY_GRADE_UNIT_BOND`). The 2.96x spread
  // between the two units is the judge's measured grading asymmetry (tension reaches grade >= 2 on
  // about half of turns, trust is graded 0 on about 80%), written down where it can be argued with.
  // Derived to reproduce the shipped 3.1 pace (tier 5 in about 99/98 turns) after the shared warmth
  // term and the chemistry ladder are both gone; re-derive on a full week of 4.0 data.
  double grade_unit_bond = 0.0786;
  // Raw score per grade step on the chemistry axes (`AFFINITY_GRADE_UNIT_CHEM`).
  double grade_unit_chem = 0.0266;
  // Extra multiplier on negative raw scores (`AFFINITY_NEG_FACTOR`): keeps 2.0's "slow up, fast
  // down" asymmetry.
  double neg_factor = 1.5;
  // Positive-delta damping per tier 1..=5 (`AFFINITY_TIER_DECAY`).
  std::array<double, 5> tier_decay{1.0, 0.70, 0.45, 0.25, 0.10};
  // Cross-line penalty ceiling as a multiple of the line's unit (`AFFINITY_CROSS_PENALTY_RATIO`):
  // kappa_line = ratio * u_line. Tying kappa to the unit makes the double-high break-even
  // independent of the unit: per-line units would otherwise silently move the wall. 5/6 = the 3.x
  // kappa/u ratio (0.05/0.06) made definitional.
  double cross_penalty_ratio = 5.0 / 6.0;
  // Counterpart line score where the penalty starts (`AFFINITY_CROSS_PENALTY_START`).
  double cross_penalty_start = 0.35;
  // Commit threshold theta (`AFFINITY_DELTA_THRESHOLD`); 0 commits every turn.
  double delta_threshold = 0.0;
  // Multiplier on the judge's positive raw component for demo sessions (`AFFINITY_DEMO_BOOST`);
  // rule nudges are unaffected.
  double demo_boost = 1.4;
  // Endpoint floor ratio phi (`AFFINITY_FLOOR_RATIO`): a level-1 verdict reads phi * counterpart
  // instead of 0. Must stay <= 0.24 so the floor can never touch a level-2 verdict (1/3 * B(0) is
  // about 0.2436).
  double floor_ratio = 0.2;
  // Endpoint absence decay per day (`AFFINITY_TIME_DECAY_RATE`).
  double time_decay_rate = 0.02;
  // Endpoint absence decay floor (`AFFINITY_TIME_DECAY_FLOOR`).
  double time_decay_floor = 0.5;
  // Weight of one substantive turn of a date's verdict (`AFFINITY_ACTIVITY_TURN_SHARE`); see
  // `activity_weight`.
  double activity_turn_share = 0.25;
  // Turns that count toward a `short` date (`AFFINITY_ACTIVITY_TURN_CAP_SHORT`).
  std::uint32_t activity_turn_cap_short = 12;
  // Turns that count toward a `mid` date (`AFFINITY_ACTIVITY_TURN_CAP_MID`).
  std::uint32_t activity_turn_cap_mid = 32;

  // How many per-turn verdicts a date's single verdict is worth: `min(turns, cap) * share`, the cap
  // set by the date's duration.
  [[nodiscard]] double activity_weight(std::uint32_t turns, DateDuration duration) const;

  bool operator==(const AffinityTuning&) const = default;
};

// Friendship-line tier (pure function of `bond_score`). The wire key is the frontend's lookup;
// Chinese display lives in the frontend.
enum class BondLabel : std::uint8_t {
  Hatred,
  Dislike,
  Acquaintance,
  Friend,
  CloseFriend,
  Confidant,
  Soulmate,
};

std::string_view as_key(BondLabel self);

// Chinese display name, as the relationship journal words a tier moment.
std::string_view zh(BondLabel self);

// Position on the ladder: -2 (hatred) ..= 4 (soulmate), with acquaintance at 0.
std::int8_t rank(BondLabel self);

// Name a signed tier (`signed_tier`); tier -1 is nameless and reads as tier 1. Out-of-range clamps
// rather than panicking: the input can come from a stored column written by a newer engine, one
// whose ladder has more rungs than this build knows about.
BondLabel BondLabel_from_tier(std::int8_t tier);

// Name the tier a raw bond score falls in, for callers holding a score without an `Affinity` (a
// projection row, say).
BondLabel BondLabel_from_score(double score);

void to_json(Json& j, BondLabel value);
void from_json(const Json& j, BondLabel& value);

// Romance-line tier (pure function of `chemistry_score`).
enum class ChemistryLabel : std::uint8_t {
  Resentment,
  Spark,
  Flirtation,
  Crush,
  Lover,
  Beloved,
};

std::string_view as_key(ChemistryLabel self);

// Chinese display name; see `zh(BondLabel)`.
std::string_view zh(ChemistryLabel self);

// Position on the ladder: -1 (resentment) ..= 4 (beloved), with spark at 0.
std::int8_t rank(ChemistryLabel self);

// Name a signed tier; see `BondLabel_from_tier`.
ChemistryLabel ChemistryLabel_from_tier(std::int8_t tier);

// Name the tier a raw chemistry score falls in.
ChemistryLabel ChemistryLabel_from_score(double score);

void to_json(Json& j, ChemistryLabel value);
void from_json(const Json& j, ChemistryLabel& value);

// Patience band for the PDE judge. Three bands, not five: the judge prompt prescribes one
// interaction register per band (how curt the tone runs, whether irritation shows), and the engine
// states which band applies.
enum class PatienceBand : std::uint8_t { Low, Mid, High };

// One line's tier transition this turn, as serialised keys.
struct LabelTransition {
  std::string from;
  std::string to;

  bool operator==(const LabelTransition&) const = default;
};

void to_json(Json& j, const LabelTransition& value);
void from_json(const Json& j, LabelTransition& value);

// Per-turn tier transition across the two lines. A `none` field is skipped on output, so a JSON
// object only carries the line(s) that actually moved.
struct TurnLabelChanges {
  std::optional<LabelTransition> bond = std::nullopt;
  std::optional<LabelTransition> chemistry = std::nullopt;

  [[nodiscard]] bool is_empty() const;

  bool operator==(const TurnLabelChanges&) const = default;
};

void to_json(Json& j, const TurnLabelChanges& value);
void from_json(const Json& j, TurnLabelChanges& value);

struct Affinity {
  Uuid id;
  Uuid session_id;
  Uuid user_id;
  Uuid instance_id;
  // 0.0 ..= 1.0 (derived cache, 4.0; see `refresh_endpoints`).
  double warmth;
  // BOND_FLOOR ..= 1.0.
  double trust;
  // BOND_FLOOR ..= 1.0.
  double intrigue;
  // CHEM_FLOOR ..= 1.0.
  double intimacy;
  // 0.0 ..= 1.0 (derived cache, 4.0).
  double patience;
  // CHEM_FLOOR ..= 1.0.
  double tension;
  // Judge's last absolute warmth level (1..=3). Authoritative; `warmth` is a materialised cache of
  // `endpoint_value` over it.
  std::int16_t warmth_grade;
  // Judge's last absolute patience level (1..=3).
  std::int16_t patience_grade;
  std::int32_t ghost_streak;
  std::optional<Timestamp> last_ghost_at;
  std::int32_t total_ghosts;
  // LLM-written [feelings] narrative (spec 2026-09-03). One clause per session, rewritten by the
  // affinity_summary task on movement turns; nullopt = never summarised, so the prompt block is
  // omitted.
  std::optional<std::string> feeling_clause;
  std::optional<Timestamp> feeling_clause_at;
  // The pair's settled status and cold-war flag (affinity 5.0). Independent of the four axes: they
  // move it only through asks, never by threshold.
  Relationship relationship;
  Timestamp created_at;
  Timestamp updated_at;

  // Apply committed deltas directly, clamping each axis to its range. Damping lives in
  // `grade_turn`'s tier decay, so a committed delta means exactly what it says.
  void apply_deltas(const AffinityDeltas& d);

  // Per-day drift on the line axes only (intrigue cools, tension softens). The old patience
  // up-drift is retired: absence handling for the two endpoints lives in `refresh_endpoints`'
  // multiplicative decay, which cools rather than heals: an old friend's resilience comes from
  // B(bond), not from a drift patch. Cooling stops at `0`; an axis below zero is left as it is, so
  // absence neither deepens nor heals it.
  void apply_time_decay();

  // Recompute the two derived endpoints from the authoritative facts (judge levels + line scores +
  // time since last update). Runs wherever `apply_time_decay` runs: the row-locked persist and the
  // in-memory read paths. Line scores no longer contain warmth, so there is no circularity.
  void refresh_endpoints(const AffinityTuning& t);

  // A relationship with no stored row, for read-only callers that must not create one: the values
  // a fresh `companion_affinity` row takes from its column defaults (empty lines, level-2
  // endpoints). Every id is nil, so the value is never to be persisted.
  static Affinity unrecorded();

  // `BOND_FLOOR..=1` friendship composite. Mirrors the `bond` generated column in migration 0097.
  [[nodiscard]] double bond_score() const;

  // `CHEM_FLOOR..=1` romance composite. Mirrors the `chemistry` generated column in migration 0097.
  [[nodiscard]] double chemistry_score() const;

  // 1..=5 friendship-line tier as readers act on it (`tier_index`).
  [[nodiscard]] std::uint8_t bond_tier() const;

  // 1..=5 romance-line tier as readers act on it (`tier_index`).
  [[nodiscard]] std::uint8_t chem_tier() const;

  // Signed friendship-line tier (`signed_tier`). Persisted to `companion_affinity.bond_tier` so SQL
  // consumers get the engine's own result instead of re-deriving it.
  [[nodiscard]] std::int8_t bond_tier_signed() const;

  // Signed romance-line tier; persisted to `companion_affinity.chem_tier`.
  [[nodiscard]] std::int8_t chem_tier_signed() const;

  // Friendship-line tier label.
  [[nodiscard]] BondLabel bond_label() const;

  // Romance-line tier label.
  [[nodiscard]] ChemistryLabel chemistry_label() const;

  // Set `line`'s two axes from `before` so the line sits one signed tier below where `before` had
  // it (spec 2026-10-05 §6.2-6.3, 2026-12-08-affinity-51-design.md §5.2). A drop that stays at or
  // above zero scales both axes by one factor; one that ends below zero moves both by one amount,
  // and an axis that would pass the line's floor stops there with the rest taken off the other.
  // Reads only `before`: whatever this turn already did to the line is replaced, not stacked.
  void drop_line_tier(const Affinity& before, AffinityLine line);

  // What an accepted break-up costs (spec
  // 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md §2):
  // a chemistry score at `0` or above lands on `BREAK_UP_CHEMISTRY` with both axes equal, and
  // `true` is returned; a score already below `0` is left as it is, as a break-up never raises it.
  // Bond and the two judge levels are not touched.
  bool break_up_chemistry();

  // Hold `line` to a one-tier shift from `before`. When this affinity has the line above
  // `tier_raise_target` or below `tier_drop_target` of its `before` score, both its axes are pulled
  // back along their own deltas by one ratio so the line lands on that cap, and the result is
  // `true`; a shift inside the band changes nothing and is `false` (spec
  // 2026-11-12-activity-sub-session-design.md §6.3).
  bool cap_line_shift(const Affinity& before, AffinityLine line);

  // Coarse 1..=3 intimacy rung for the PDE image gate, taken over whichever line is further along.
  // Rung 1 = both lines still tier 1; rung 3 = at or above `INTIMACY_RUNG3_LO`; rung 2 = everything
  // between. `max` rather than a sum so a purely romantic track and a purely companionable one can
  // each unlock on their own.
  //
  // The bottom cut folds `TIER1_HI` and so cannot drift away from the `Acquaintance` / `Spark`
  // labels the rest of the system shows. The top cut is deliberately its own constant, set below
  // the tier-5 apex.
  [[nodiscard]] std::uint8_t intimacy_rung() const;

  // Patience band. Reads the raw axis, not a composite: `patience` is rule-owned and stays outside
  // both folds.
  [[nodiscard]] PatienceBand patience_band() const;

  bool operator==(const Affinity&) const = default;
};

void to_json(Json& j, const Affinity& value);
void from_json(const Json& j, Affinity& value);

// base(g) = (g-1)/3 in {0, 1/3, 2/3}; out-of-range stored levels clamp. B(x) = 1 + lambda * (x -
// TIER2_HI), lambda = (B_MAX - 1)/(1 - TIER2_HI) = 10/13. Below the pivot the endpoint is damped
// under its base; above it, boosted.
double endpoint_boost(double counterpart);

// Multiplicative absence decay: 1 - rate * days, floored. Linear like the line-axis drift; the
// floor keeps long absence from zeroing a relationship.
double endpoint_time_decay(double days, double rate, double floor);

// One endpoint's real value. The phi * x floor only ever acts on level 1 (phi * x <= phi < 1/3 *
// B(0) for phi <= 0.2): a cold verdict decays to a relationship-scaled ember instead of an absolute
// zero, and it can never overwrite a non-cold verdict. clamp01 is float insurance, not mechanism.
double endpoint_value(std::int16_t level, double counterpart, double decay, double floor_ratio);

// The signed tier of a line score: -3, -2, -1, then 1..=5; never 0. The single authority for the
// tier ladder: the `bond_tier`/`chem_tier` columns are this function's result projected for SQL
// consumers, and clients read that rather than re-deriving (spec 2026-08-17-affinity-41-design.md
// §3.1). One ladder serves both lines; chemistry cannot score below `CHEM_FLOOR`, so it never reads
// -3.
std::int8_t signed_tier(double score);

// The tier as the readers that branch on it act on it: 1..=5, every tier below 1 reading as 1 (spec
// 2026-12-08-affinity-51-design.md §5.6). Gates, wear ladders, tone lines, recall and the grade
// pipeline's damping all read this; what is stored and served reads `signed_tier`.
std::uint8_t tier_index(double score);

// The lowest score of `tier` (1..=5, clamped).
double tier_floor(std::uint8_t tier);

// Where a refused action leaves `line` scored `score`: one signed tier down (tier 1 to tier -1), at
// the same relative position inside the tier; the line's bottom tier goes to the line's floor (spec
// 2026-10-05-chat-user-actions-design.md §6.2, 2026-12-08-affinity-51-design.md §5.2).
double tier_drop_target(AffinityLine line, double score);

// Where a line scored `score` stands after rising one signed tier: the same relative position
// inside the tier above (tier -1 rises into tier 1). Tier 5 has nothing above it and goes to 1.0,
// so the axis clamp alone bounds it. The mirror of `tier_drop_target`.
double tier_raise_target(double score);

// Tier transition over a delta-only span (before = post-decay/pre-delta, after = post-delta).
// nullopt when neither line crossed a tier.
std::optional<TurnLabelChanges> diff_labels(const Affinity& before, const Affinity& after);

// Signed judge grades, one per line axis, -4..=4 (out-of-range input is clamped). 0 = nothing
// happened, the overwhelmingly common verdict. `warmth` and `patience` are absent by construction:
// they are absolute levels on the derived channel (`EndpointLevelReads`), not graded deltas.
struct AxisGrades {
  std::int8_t trust = 0;
  std::int8_t intrigue = 0;
  std::int8_t intimacy = 0;
  std::int8_t tension = 0;

  bool operator==(const AxisGrades&) const = default;
};

void to_json(Json& j, const AxisGrades& value);
void from_json(const Json& j, AxisGrades& value);

// Per-axis balance the threshold gate is still holding back. Persisted as JSONB on the affinity
// row; an absent column reads as all-zero. A stale `"warmth"` key from pre-4.0 rows is ignored on
// input and drains naturally.
struct PendingDeltas {
  double trust = 0.0;
  double intrigue = 0.0;
  double intimacy = 0.0;
  double tension = 0.0;

  [[nodiscard]] bool is_zero() const;

  // Zero `line`'s two axes: a dropped line keeps nothing buffered that could land on a later turn.
  void clear_line(AffinityLine line);

  bool operator==(const PendingDeltas&) const = default;
};

void to_json(Json& j, const PendingDeltas& value);
void from_json(const Json& j, PendingDeltas& value);

// Per-axis cross-line penalty assessed in one turn (always >= 0).
struct CrossPenaltyAssessed {
  double trust = 0.0;
  double intrigue = 0.0;
  double intimacy = 0.0;
  double tension = 0.0;

  [[nodiscard]] bool is_zero() const;

  bool operator==(const CrossPenaltyAssessed&) const = default;
};

void to_json(Json& j, const CrossPenaltyAssessed& value);
void from_json(const Json& j, CrossPenaltyAssessed& value);

// One turn through the 4.0 pipeline. `raw` = grade conversion + rule deltas, pre-decay: what the
// event row records as `deltas`. `committed` = what actually applies to the axes this turn (zero
// while the gate holds). `pending` = the gate's new balance. The `warmth`/`patience` fields of
// `raw` and `committed` are always 0.0: the endpoints left the graded pipeline (see
// `refresh_endpoints`).
struct GradeTurnOutcome {
  AffinityDeltas raw;
  AffinityDeltas committed;
  PendingDeltas pending;
  // Cross-line penalty *assessed* this turn, per axis.
  //
  // Assessed, not applied. It is subtracted inside rho before the threshold gate, so on a turn the
  // gate buffers, nothing has reached the axis yet: the amount rides along in `pending` rather than
  // being lost (the gate re-times commits, it never rescales them), and the caller's axis clamp can
  // swallow part of a commit besides. The penalty scales with the applied grade, so it is not
  // derivable from the grades alone and is recorded rather than reconstructed.
  CrossPenaltyAssessed cross_penalty_assessed;
};

// Run one judge verdict through conversion, tier decay, cross-line penalty and the threshold gate.
// Pure: reads the *pre-turn* affinity snapshot (all axes use the same tier lookup, so ordering
// inside a turn cannot matter) and returns what to apply; the caller owns clamping and persistence.
GradeTurnOutcome grade_turn(const Affinity& a, const AxisGrades& grades, const AffinityDeltas& rule,
                            const PendingDeltas& pending, double boost, const AffinityTuning& t);

// A date's one verdict through the same pipeline as a turn, worth `weight` turns
// (`AffinityTuning::activity_weight`): no rule nudges, and `raw`, the real score and the assessed
// cross penalty all scale by `weight` before the threshold gate, so `committed` is `grade_turn`'s
// times `weight` whenever the gate is open. Pure; the caller owns the one-tier cap and persistence.
GradeTurnOutcome grade_weighted(const Affinity& a, const AxisGrades& grades,
                                const PendingDeltas& pending, double boost, const AffinityTuning& t,
                                double weight);

} // namespace eros::core
