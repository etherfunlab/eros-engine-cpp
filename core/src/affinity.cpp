// SPDX-License-Identifier: MIT
#include "eros/core/affinity.hpp"

#include "affinity_internal.hpp"

#include "eros/core/relationship.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace eros::core {

namespace {

using detail::Fields;
using detail::NEG1_LO;
using detail::NEG2_LO;
using detail::read_struct;

// `(Utc::now() - then).num_minutes() as f64 / (60.0 * 24.0)`: whole minutes, truncated toward zero.
double days_since(Timestamp then) {
  return static_cast<double>((utc_now() - then).num_minutes()) / (60.0 * 24.0);
}

double clamp(double v, double lo, double hi) {
  if (v < lo) {
    return lo;
  }
  if (v > hi) {
    return hi;
  }
  return v;
}

// Floor of the top intimacy rung, on `max(bond_score, chemistry_score)`. Sits *inside* tier 4
// rather than on the tier-5 edge, deliberately loose: the rung ladder exists to stop a stranger
// talking their way into a nude, not to make intimacy expensive, and gating the top rung at the
// apex (`TIER4_HI`) is a wall rather than a gate. The bottom rung still folds `TIER1_HI`, so only
// this cut is independent: keep it in `(TIER3_HI, TIER4_HI)` so the rungs stay coarser than the
// tier ladder they sit on. Tunable.
constexpr double INTIMACY_RUNG3_LO = 0.76;

static_assert(TIER3_HI < INTIMACY_RUNG3_LO && INTIMACY_RUNG3_LO < TIER4_HI,
              "the top intimacy rung must open inside tier 4, not at the apex");

// Patience band cut-points: low = [0, LO), mid = [LO, HI), high = [HI, 1]. Separate from the tier
// ladder on purpose: `patience` is rule-owned and never folded into either composite, so it
// carries its own cuts. These mirror the three bands the PDE judge prompt already prescribes; the
// engine owns them so the judge classifies against a stated band instead of comparing floats
// itself. Tunable.
constexpr double PATIENCE_LO = 0.35;
constexpr double PATIENCE_HI = 0.65;

constexpr auto AFFINITY_LINE_WIRE = std::to_array<Wire<AffinityLine>>({
    {AffinityLine::Bond, "bond"},
    {AffinityLine::Chemistry, "chemistry"},
});

constexpr auto BOND_LABEL_WIRE = std::to_array<Wire<BondLabel>>({
    {BondLabel::Hatred, "hatred"},
    {BondLabel::Dislike, "dislike"},
    {BondLabel::Acquaintance, "acquaintance"},
    {BondLabel::Friend, "friend"},
    {BondLabel::CloseFriend, "close_friend"},
    {BondLabel::Confidant, "confidant"},
    {BondLabel::Soulmate, "soulmate"},
});

constexpr auto CHEMISTRY_LABEL_WIRE = std::to_array<Wire<ChemistryLabel>>({
    {ChemistryLabel::Resentment, "resentment"},
    {ChemistryLabel::Spark, "spark"},
    {ChemistryLabel::Flirtation, "flirtation"},
    {ChemistryLabel::Crush, "crush"},
    {ChemistryLabel::Lover, "lover"},
    {ChemistryLabel::Beloved, "beloved"},
});

// base(g) = (g-1)/3 in {0, 1/3, 2/3}; out-of-range stored levels clamp.
double endpoint_base(std::int16_t level) {
  return static_cast<double>(std::clamp<std::int16_t>(level, 1, 3) - 1) / 3.0;
}

// Tiers 1..=5; a score below zero reads tier 1.
std::uint8_t tier_above_zero(double score) {
  if (score < TIER1_HI) {
    return 1;
  }
  if (score < TIER2_HI) {
    return 2;
  }
  if (score < TIER3_HI) {
    return 3;
  }
  if (score < TIER4_HI) {
    return 4;
  }
  return 5;
}

using Bounds = std::pair<double, double>;

// Lower and upper bound of each signed tier, index 0 = tier -3 through index 7 = tier 5
// (`tier_slot`): the same cuts as `signed_tier`, with tier 5 closed at 1.0.
constexpr auto TIER_BOUNDS = std::to_array<Bounds>({
    {BOND_FLOOR, NEG2_LO},
    {NEG2_LO, NEG1_LO},
    {NEG1_LO, 0.0},
    {0.0, TIER1_HI},
    {TIER1_HI, TIER2_HI},
    {TIER2_HI, TIER3_HI},
    {TIER3_HI, TIER4_HI},
    {TIER4_HI, 1.0},
});

// `TIER_BOUNDS` index of a signed tier: -3 is 0, -1 is 2, 1 is 3, 5 is 7.
std::size_t tier_slot(std::int8_t tier) {
  const std::int8_t t = std::clamp<std::int8_t>(tier, -3, 5);
  if (t < 0) {
    return static_cast<std::size_t>(t + 3);
  }
  return static_cast<std::size_t>(t + 2);
}

// Keeps a dropped line strictly inside the tier below, clear of float error at its edges: a target
// exactly on a lower bound can scale back to a hair under it and cost a second tier.
constexpr double TIER_DROP_EPS = 1e-6;

// The same relative position as `score` holds in `from`'s bounds, inside `to`'s, kept
// `TIER_DROP_EPS` clear of both of `to`'s edges.
double same_position(double score, Bounds from, Bounds to) {
  const double pos = std::clamp((score - from.first) / (from.second - from.first), 0.0, 1.0);
  return std::clamp(to.first + (pos * (to.second - to.first)), to.first + TIER_DROP_EPS,
                    to.second - TIER_DROP_EPS);
}

// The pipeline behind `grade_turn` (`weight` 1.0) and `grade_weighted`. `weight` scales each axis's
// raw score, real score rho and assessed penalty ahead of the threshold gate; the grades
// themselves stay in -4..=4.
GradeTurnOutcome grade_scaled(const Affinity& a, const AxisGrades& grades,
                              const AffinityDeltas& rule, const PendingDeltas& pending,
                              double boost, const AffinityTuning& t, double weight) {
  // Pre-turn snapshot: every axis reads the same tiers and counterparts.
  const double bond = a.bond_score();
  const double chem = a.chemistry_score();
  const auto bond_tier = static_cast<std::size_t>(tier_index(bond));
  const auto chem_tier = static_cast<std::size_t>(tier_index(chem));

  const auto decay = [&t](std::size_t tier) { return t.tier_decay[tier - 1]; };
  // kappa_line = ratio * u_line, so the break-even below is unit-independent.
  const auto penalty = [&t](double counterpart, double kappa) {
    const double start = t.cross_penalty_start;
    const double ramp = std::pow(std::fmax(counterpart - start, 0.0) / (1.0 - start), 2.0);
    return kappa * ramp;
  };

  // grade -> raw at the line's unit: positive grades earn unit x boost, negative grades cost unit x
  // neg_factor. Rule nudges join pre-decay.
  const auto raw = [&t, boost](std::int8_t grade, double rule_d, double unit) {
    const double g = static_cast<double>(std::clamp<std::int8_t>(grade, -4, 4));
    const double judge = g >= 0.0 ? g * unit * boost : g * unit * t.neg_factor;
    return judge + rule_d;
  };

  // rho = D*max(r,0) + min(r,0) - P: positive part damped, negative part full price, and the cross
  // penalty assessed in PROPORTION to the grade actually applied: P = kappa*phi(y)*(|g|/4),
  // kappa = ratio*u.
  //
  // Ignoring rule nudges, rho factorises:
  //     g > 0:  rho = g*u * (D_k - ratio*phi(y)/4)
  //     g < 0:  rho = g*u * (lambda- + ratio*phi(y)/4)      (no decay on the negative part)
  // Neither bracket contains g OR u, so the outcome cannot change sign between grades at a fixed
  // position, and the break-even position phi(y*) = 4*D_k/ratio is the SAME for both lines
  // regardless of their units. The negative bracket is always positive, so a negative verdict
  // always lowers the axis.
  //
  // It does NOT make every positive verdict a gain: past y* every grade nets negative, uniformly.
  //
  // Rule nudges sit outside this: they join `r` before decay but are not part of `g`, so a large
  // enough opposing nudge could in principle invert the sign. None can today: the only rule deltas
  // reaching a graded axis are intrigue +0.02 and tension +0.03, both positive.
  //
  // Magnitude, not sign: a negative grade already moves the axis away from the double-high position
  // the penalty exists to discourage, so it pays in proportion too rather than at a flat rate.
  const auto real = [&](double r, std::size_t own_tier, double counterpart, double kappa,
                        std::int8_t grade) {
    const double p = penalty(counterpart, kappa) *
                     static_cast<double>(std::min(std::abs(static_cast<int>(grade)), 4)) / 4.0;
    return std::pair<double, double>{(decay(own_tier) * std::fmax(r, 0.0)) + std::fmin(r, 0.0) - p,
                                     p};
  };

  // Threshold gate: signed accumulation, everything commits once |acc| >= theta.
  const auto gate = [&t](double rho, double pend) {
    const double acc = pend + rho;
    if (std::fabs(acc) >= t.delta_threshold) {
      return std::pair<double, double>{acc, 0.0};
    }
    return std::pair<double, double>{0.0, acc};
  };

  // (raw, committed, pending, assessed) of one axis.
  const auto axis = [&](std::int8_t grade, double rule_d, std::size_t own_tier, double counterpart,
                        double pend, double unit) {
    const double r = raw(grade, rule_d, unit);
    const double kappa = t.cross_penalty_ratio * unit;
    const auto [real_rho, real_charged] = real(r, own_tier, counterpart, kappa, grade);
    const double rho = real_rho * weight;
    const double charged = real_charged * weight;
    const auto [committed, held] = gate(rho, pend);
    return std::array<double, 4>{r * weight, committed, held, charged};
  };

  const auto [t_raw, t_com, t_pend, t_pen] =
      axis(grades.trust, rule.trust, bond_tier, chem, pending.trust, t.grade_unit_bond);
  const auto [ig_raw, ig_com, ig_pend, ig_pen] =
      axis(grades.intrigue, rule.intrigue, bond_tier, chem, pending.intrigue, t.grade_unit_bond);
  const auto [im_raw, im_com, im_pend, im_pen] =
      axis(grades.intimacy, rule.intimacy, chem_tier, bond, pending.intimacy, t.grade_unit_chem);
  const auto [tn_raw, tn_com, tn_pend, tn_pen] =
      axis(grades.tension, rule.tension, chem_tier, bond, pending.tension, t.grade_unit_chem);

  return GradeTurnOutcome{
      .raw =
          AffinityDeltas{
              .warmth = 0.0, // endpoints are derived, never graded: see refresh_endpoints
              .trust = t_raw,
              .intrigue = ig_raw,
              .intimacy = im_raw,
              .patience = 0.0,
              .tension = tn_raw,
          },
      .committed =
          AffinityDeltas{
              .warmth = 0.0,
              .trust = t_com,
              .intrigue = ig_com,
              .intimacy = im_com,
              .patience = 0.0,
              .tension = tn_com,
          },
      .pending =
          PendingDeltas{
              .trust = t_pend,
              .intrigue = ig_pend,
              .intimacy = im_pend,
              .tension = tn_pend,
          },
      .cross_penalty_assessed =
          CrossPenaltyAssessed{
              .trust = t_pen,
              .intrigue = ig_pen,
              .intimacy = im_pen,
              .tension = tn_pen,
          },
  };
}

} // namespace

// ---- AffinityLine ----

std::string_view as_str(AffinityLine self) {
  switch (self) {
  case AffinityLine::Bond:
    return "bond";
  case AffinityLine::Chemistry:
    return "chemistry";
  }
  throw std::logic_error("enumerator out of range");
}

double floor(AffinityLine self) {
  switch (self) {
  case AffinityLine::Bond:
    return BOND_FLOOR;
  case AffinityLine::Chemistry:
    return CHEM_FLOOR;
  }
  throw std::logic_error("enumerator out of range");
}

std::int8_t bottom_tier(AffinityLine self) {
  switch (self) {
  case AffinityLine::Bond:
    return -3;
  case AffinityLine::Chemistry:
    return -2;
  }
  throw std::logic_error("enumerator out of range");
}

void to_json(Json& j, AffinityLine value) { enum_to_json(j, value, AFFINITY_LINE_WIRE); }
void from_json(const Json& j, AffinityLine& value) { enum_from_json(j, value, AFFINITY_LINE_WIRE); }

// ---- AffinityDeltas ----

void to_json(Json& j, const AffinityDeltas& value) {
  j = Json::object();
  j["warmth"] = value.warmth;
  j["trust"] = value.trust;
  j["intrigue"] = value.intrigue;
  j["intimacy"] = value.intimacy;
  j["patience"] = value.patience;
  j["tension"] = value.tension;
}

void from_json(const Json& j, AffinityDeltas& value) {
  value = read_struct(j, [](Fields& fields) {
    return AffinityDeltas{
        .warmth = fields.required<double>("warmth"),
        .trust = fields.required<double>("trust"),
        .intrigue = fields.required<double>("intrigue"),
        .intimacy = fields.required<double>("intimacy"),
        .patience = fields.required<double>("patience"),
        .tension = fields.required<double>("tension"),
    };
  });
}

// ---- AffinityTuning ----

double AffinityTuning::activity_weight(std::uint32_t turns, DateDuration duration) const {
  std::uint32_t cap = 0;
  switch (duration) {
  case DateDuration::Short:
    cap = activity_turn_cap_short;
    break;
  case DateDuration::Mid:
    cap = activity_turn_cap_mid;
    break;
  }
  return static_cast<double>(std::min(turns, cap)) * activity_turn_share;
}

// ---- Endpoint derivation (affinity 4.0) ----
//
// warmth and patience are no longer accumulated state: the judge reports a coarse absolute level
// (1 cold / 2 baseline / 3 warm) and the engine folds it into a continuous value using the
// counterpart LINE score: chemistry warms warmth, bond funds patience. Amplification, not
// correlation. Design spec: docs/superpowers/specs/2026-08-16-affinity-40-design.md

double endpoint_boost(double counterpart) {
  const double slope = (ENDPOINT_BOOST_MAX - 1.0) / (1.0 - TIER2_HI);
  return 1.0 + (slope * (counterpart - TIER2_HI));
}

double endpoint_time_decay(double days, double rate, double floor) {
  return std::fmax(1.0 - (rate * std::fmax(days, 0.0)), floor);
}

double endpoint_value(std::int16_t level, double counterpart, double decay, double floor_ratio) {
  const double boosted = endpoint_base(level) * endpoint_boost(counterpart);
  return std::clamp(std::fmax(boosted, floor_ratio * counterpart) * decay, 0.0, 1.0);
}

// ---- Tier ladder ----

std::int8_t signed_tier(double score) {
  if (score >= 0.0) {
    return static_cast<std::int8_t>(tier_above_zero(score));
  }
  if (score >= NEG1_LO) {
    return -1;
  }
  if (score >= NEG2_LO) {
    return -2;
  }
  return -3;
}

std::uint8_t tier_index(double score) { return tier_above_zero(score); }

double tier_floor(std::uint8_t tier) {
  return TIER_BOUNDS[tier_slot(static_cast<std::int8_t>(std::clamp<std::uint8_t>(tier, 1, 5)))]
      .first;
}

double tier_drop_target(AffinityLine line, double score) {
  const std::int8_t k = signed_tier(score);
  if (k <= bottom_tier(line)) {
    return floor(line);
  }
  const std::size_t i = tier_slot(k);
  return same_position(score, TIER_BOUNDS[i], TIER_BOUNDS[i - 1]);
}

double tier_raise_target(double score) {
  const std::int8_t k = signed_tier(score);
  if (k == 5) {
    return 1.0;
  }
  const std::size_t i = tier_slot(k);
  return same_position(score, TIER_BOUNDS[i], TIER_BOUNDS[i + 1]);
}

// ---- BondLabel ----

std::string_view as_key(BondLabel self) {
  switch (self) {
  case BondLabel::Hatred:
    return "hatred";
  case BondLabel::Dislike:
    return "dislike";
  case BondLabel::Acquaintance:
    return "acquaintance";
  case BondLabel::Friend:
    return "friend";
  case BondLabel::CloseFriend:
    return "close_friend";
  case BondLabel::Confidant:
    return "confidant";
  case BondLabel::Soulmate:
    return "soulmate";
  }
  throw std::logic_error("enumerator out of range");
}

std::string_view zh(BondLabel self) {
  switch (self) {
  case BondLabel::Hatred:
    return "恨";
  case BondLabel::Dislike:
    return "讨厌";
  case BondLabel::Acquaintance:
    return "刚认识";
  case BondLabel::Friend:
    return "朋友";
  case BondLabel::CloseFriend:
    return "密友";
  case BondLabel::Confidant:
    return "知己";
  case BondLabel::Soulmate:
    return "灵魂伴侣";
  }
  throw std::logic_error("enumerator out of range");
}

std::int8_t rank(BondLabel self) {
  switch (self) {
  case BondLabel::Hatred:
    return -2;
  case BondLabel::Dislike:
    return -1;
  case BondLabel::Acquaintance:
    return 0;
  case BondLabel::Friend:
    return 1;
  case BondLabel::CloseFriend:
    return 2;
  case BondLabel::Confidant:
    return 3;
  case BondLabel::Soulmate:
    return 4;
  }
  throw std::logic_error("enumerator out of range");
}

BondLabel BondLabel_from_tier(std::int8_t tier) {
  if (tier <= -3) {
    return BondLabel::Hatred;
  }
  if (tier == -2) {
    return BondLabel::Dislike;
  }
  if (tier <= 1) {
    return BondLabel::Acquaintance;
  }
  if (tier == 2) {
    return BondLabel::Friend;
  }
  if (tier == 3) {
    return BondLabel::CloseFriend;
  }
  if (tier == 4) {
    return BondLabel::Confidant;
  }
  return BondLabel::Soulmate;
}

BondLabel BondLabel_from_score(double score) { return BondLabel_from_tier(signed_tier(score)); }

void to_json(Json& j, BondLabel value) { enum_to_json(j, value, BOND_LABEL_WIRE); }
void from_json(const Json& j, BondLabel& value) { enum_from_json(j, value, BOND_LABEL_WIRE); }

// ---- ChemistryLabel ----

std::string_view as_key(ChemistryLabel self) {
  switch (self) {
  case ChemistryLabel::Resentment:
    return "resentment";
  case ChemistryLabel::Spark:
    return "spark";
  case ChemistryLabel::Flirtation:
    return "flirtation";
  case ChemistryLabel::Crush:
    return "crush";
  case ChemistryLabel::Lover:
    return "lover";
  case ChemistryLabel::Beloved:
    return "beloved";
  }
  throw std::logic_error("enumerator out of range");
}

std::string_view zh(ChemistryLabel self) {
  switch (self) {
  case ChemistryLabel::Resentment:
    return "怨";
  case ChemistryLabel::Spark:
    return "心动";
  case ChemistryLabel::Flirtation:
    return "暧昧";
  case ChemistryLabel::Crush:
    return "迷恋";
  case ChemistryLabel::Lover:
    return "恋人";
  case ChemistryLabel::Beloved:
    return "挚爱";
  }
  throw std::logic_error("enumerator out of range");
}

std::int8_t rank(ChemistryLabel self) {
  switch (self) {
  case ChemistryLabel::Resentment:
    return -1;
  case ChemistryLabel::Spark:
    return 0;
  case ChemistryLabel::Flirtation:
    return 1;
  case ChemistryLabel::Crush:
    return 2;
  case ChemistryLabel::Lover:
    return 3;
  case ChemistryLabel::Beloved:
    return 4;
  }
  throw std::logic_error("enumerator out of range");
}

ChemistryLabel ChemistryLabel_from_tier(std::int8_t tier) {
  if (tier <= -2) {
    return ChemistryLabel::Resentment;
  }
  if (tier <= 1) {
    return ChemistryLabel::Spark;
  }
  if (tier == 2) {
    return ChemistryLabel::Flirtation;
  }
  if (tier == 3) {
    return ChemistryLabel::Crush;
  }
  if (tier == 4) {
    return ChemistryLabel::Lover;
  }
  return ChemistryLabel::Beloved;
}

ChemistryLabel ChemistryLabel_from_score(double score) {
  return ChemistryLabel_from_tier(signed_tier(score));
}

void to_json(Json& j, ChemistryLabel value) { enum_to_json(j, value, CHEMISTRY_LABEL_WIRE); }
void from_json(const Json& j, ChemistryLabel& value) {
  enum_from_json(j, value, CHEMISTRY_LABEL_WIRE);
}

// ---- Label transitions ----

void to_json(Json& j, const LabelTransition& value) {
  j = Json::object();
  j["from"] = value.from;
  j["to"] = value.to;
}

void from_json(const Json& j, LabelTransition& value) {
  value = read_struct(j, [](Fields& fields) {
    return LabelTransition{
        .from = fields.required<std::string>("from"),
        .to = fields.required<std::string>("to"),
    };
  });
}

bool TurnLabelChanges::is_empty() const { return !bond && !chemistry; }

void to_json(Json& j, const TurnLabelChanges& value) {
  j = Json::object();
  detail::put_optional(j, "bond", value.bond);
  detail::put_optional(j, "chemistry", value.chemistry);
}

void from_json(const Json& j, TurnLabelChanges& value) {
  value = read_struct(j, [](Fields& fields) {
    return TurnLabelChanges{
        .bond = fields.defaulted_option<LabelTransition>("bond"),
        .chemistry = fields.defaulted_option<LabelTransition>("chemistry"),
    };
  });
}

std::optional<TurnLabelChanges> diff_labels(const Affinity& before, const Affinity& after) {
  std::optional<LabelTransition> bond;
  if (before.bond_label() != after.bond_label()) {
    bond = LabelTransition{
        .from = std::string{as_key(before.bond_label())},
        .to = std::string{as_key(after.bond_label())},
    };
  }
  std::optional<LabelTransition> chemistry;
  if (before.chemistry_label() != after.chemistry_label()) {
    chemistry = LabelTransition{
        .from = std::string{as_key(before.chemistry_label())},
        .to = std::string{as_key(after.chemistry_label())},
    };
  }
  TurnLabelChanges changes{.bond = std::move(bond), .chemistry = std::move(chemistry)};
  if (changes.is_empty()) {
    return std::nullopt;
  }
  return changes;
}

// ---- Affinity ----

void to_json(Json& j, const Affinity& value) {
  j = Json::object();
  j["id"] = value.id;
  j["session_id"] = value.session_id;
  j["user_id"] = value.user_id;
  j["instance_id"] = value.instance_id;
  j["warmth"] = value.warmth;
  j["trust"] = value.trust;
  j["intrigue"] = value.intrigue;
  j["intimacy"] = value.intimacy;
  j["patience"] = value.patience;
  j["tension"] = value.tension;
  j["warmth_grade"] = value.warmth_grade;
  j["patience_grade"] = value.patience_grade;
  j["ghost_streak"] = value.ghost_streak;
  j["last_ghost_at"] = value.last_ghost_at;
  j["total_ghosts"] = value.total_ghosts;
  j["feeling_clause"] = value.feeling_clause;
  j["feeling_clause_at"] = value.feeling_clause_at;
  j["relationship"] = value.relationship;
  j["created_at"] = value.created_at;
  j["updated_at"] = value.updated_at;
}

void from_json(const Json& j, Affinity& value) {
  value = read_struct(j, [](Fields& fields) {
    return Affinity{
        .id = fields.required<Uuid>("id"),
        .session_id = fields.required<Uuid>("session_id"),
        .user_id = fields.required<Uuid>("user_id"),
        .instance_id = fields.required<Uuid>("instance_id"),
        .warmth = fields.required<double>("warmth"),
        .trust = fields.required<double>("trust"),
        .intrigue = fields.required<double>("intrigue"),
        .intimacy = fields.required<double>("intimacy"),
        .patience = fields.required<double>("patience"),
        .tension = fields.required<double>("tension"),
        .warmth_grade = fields.required<std::int16_t>("warmth_grade"),
        .patience_grade = fields.required<std::int16_t>("patience_grade"),
        .ghost_streak = fields.required<std::int32_t>("ghost_streak"),
        .last_ghost_at = fields.option<Timestamp>("last_ghost_at"),
        .total_ghosts = fields.required<std::int32_t>("total_ghosts"),
        .feeling_clause = fields.option<std::string>("feeling_clause"),
        .feeling_clause_at = fields.option<Timestamp>("feeling_clause_at"),
        .relationship = fields.defaulted<Relationship>("relationship", Relationship{}),
        .created_at = fields.required<Timestamp>("created_at"),
        .updated_at = fields.required<Timestamp>("updated_at"),
    };
  });
}

void Affinity::apply_deltas(const AffinityDeltas& d) {
  warmth = clamp(warmth + d.warmth, 0.0, 1.0);
  trust = clamp(trust + d.trust, BOND_FLOOR, 1.0);
  intrigue = clamp(intrigue + d.intrigue, BOND_FLOOR, 1.0);
  intimacy = clamp(intimacy + d.intimacy, CHEM_FLOOR, 1.0);
  patience = clamp(patience + d.patience, 0.0, 1.0);
  tension = clamp(tension + d.tension, CHEM_FLOOR, 1.0);
  updated_at = utc_now();
}

void Affinity::apply_time_decay() {
  const double days = days_since(updated_at);
  if (days <= 0.0) {
    return;
  }
  const auto cool = [](double v, double by) { return v > 0.0 ? std::fmax(v - by, 0.0) : v; };
  intrigue = cool(intrigue, 0.01 * days);
  tension = cool(tension, 0.005 * days);
}

void Affinity::refresh_endpoints(const AffinityTuning& t) {
  const double days = days_since(updated_at);
  const double decay = endpoint_time_decay(days, t.time_decay_rate, t.time_decay_floor);
  warmth = endpoint_value(warmth_grade, chemistry_score(), decay, t.floor_ratio);
  patience = endpoint_value(patience_grade, bond_score(), decay, t.floor_ratio);
}

Affinity Affinity::unrecorded() {
  const Timestamp now = utc_now();
  const double endpoint = endpoint_value(2, 0.0, 1.0, AffinityTuning{}.floor_ratio);
  return Affinity{
      .id = Uuid::nil(),
      .session_id = Uuid::nil(),
      .user_id = Uuid::nil(),
      .instance_id = Uuid::nil(),
      .warmth = endpoint,
      .trust = 0.0,
      .intrigue = 0.0,
      .intimacy = 0.0,
      .patience = endpoint,
      .tension = 0.0,
      .warmth_grade = 2,
      .patience_grade = 2,
      .ghost_streak = 0,
      .last_ghost_at = std::nullopt,
      .total_ghosts = 0,
      .feeling_clause = std::nullopt,
      .feeling_clause_at = std::nullopt,
      .relationship = Relationship(),
      .created_at = now,
      .updated_at = now,
  };
}

double Affinity::bond_score() const { return clamp((trust + intrigue) / 2.0, BOND_FLOOR, 1.0); }

double Affinity::chemistry_score() const {
  return clamp((intimacy + tension) / 2.0, CHEM_FLOOR, 1.0);
}

std::uint8_t Affinity::bond_tier() const { return tier_index(bond_score()); }

std::uint8_t Affinity::chem_tier() const { return tier_index(chemistry_score()); }

std::int8_t Affinity::bond_tier_signed() const { return signed_tier(bond_score()); }

std::int8_t Affinity::chem_tier_signed() const { return signed_tier(chemistry_score()); }

BondLabel Affinity::bond_label() const { return BondLabel_from_tier(bond_tier_signed()); }

ChemistryLabel Affinity::chemistry_label() const {
  return ChemistryLabel_from_tier(chem_tier_signed());
}

void Affinity::drop_line_tier(const Affinity& before, AffinityLine line) {
  double score = 0.0;
  double a = 0.0;
  double b = 0.0;
  switch (line) {
  case AffinityLine::Bond:
    score = before.bond_score();
    a = before.trust;
    b = before.intrigue;
    break;
  case AffinityLine::Chemistry:
    score = before.chemistry_score();
    a = before.intimacy;
    b = before.tension;
    break;
  }
  const double target = tier_drop_target(line, score);
  const double floor = eros::core::floor(line);
  if (score > 0.0 && target >= 0.0) {
    const double factor = target / score;
    a = a * factor;
    b = b * factor;
  } else {
    const double d = target - score;
    double x = a + d;
    double y = b + d;
    if (x < floor) {
      y -= floor - x;
      x = floor;
    }
    if (y < floor) {
      x -= floor - y;
      y = floor;
    }
    a = x;
    b = y;
  }
  a = clamp(a, floor, 1.0);
  b = clamp(b, floor, 1.0);
  switch (line) {
  case AffinityLine::Bond:
    trust = a;
    intrigue = b;
    break;
  case AffinityLine::Chemistry:
    intimacy = a;
    tension = b;
    break;
  }
}

bool Affinity::break_up_chemistry() {
  if (chemistry_score() < 0.0) {
    return false;
  }
  intimacy = BREAK_UP_CHEMISTRY;
  tension = BREAK_UP_CHEMISTRY;
  return true;
}

bool Affinity::cap_line_shift(const Affinity& before, AffinityLine line) {
  double s0 = 0.0;
  double s1 = 0.0;
  switch (line) {
  case AffinityLine::Bond:
    s0 = before.bond_score();
    s1 = bond_score();
    break;
  case AffinityLine::Chemistry:
    s0 = before.chemistry_score();
    s1 = chemistry_score();
    break;
  }
  const double up = tier_raise_target(s0);
  const double down = tier_drop_target(line, s0);
  double target = 0.0;
  if (s1 > up) {
    target = up;
  } else if (s1 < down) {
    target = down;
  } else {
    return false;
  }
  // `s1` lies strictly past a cap that sits on the far side of `s0`, so the divisor is never zero.
  const double k = (target - s0) / (s1 - s0);
  const double floor = eros::core::floor(line);
  const auto scale = [floor, k](double from, double now) {
    return clamp(from + ((now - from) * k), floor, 1.0);
  };
  switch (line) {
  case AffinityLine::Bond:
    trust = scale(before.trust, trust);
    intrigue = scale(before.intrigue, intrigue);
    break;
  case AffinityLine::Chemistry:
    intimacy = scale(before.intimacy, intimacy);
    tension = scale(before.tension, tension);
    break;
  }
  return true;
}

std::uint8_t Affinity::intimacy_rung() const {
  const double s = std::fmax(bond_score(), chemistry_score());
  if (tier_index(s) == 1) {
    return 1;
  }
  if (s < INTIMACY_RUNG3_LO) {
    return 2;
  }
  return 3;
}

PatienceBand Affinity::patience_band() const {
  if (patience < PATIENCE_LO) {
    return PatienceBand::Low;
  }
  if (patience < PATIENCE_HI) {
    return PatienceBand::Mid;
  }
  return PatienceBand::High;
}

// ---- Write-side pipeline (grades -> raw -> decay -> penalty -> gate) ----
//
// The judge reports per-axis *grades* (0..=4 magnitude + direction, folded to a signed integer at
// parse time) for the FOUR line axes; the engine owns every number. A grade converts to a raw delta
// at its line's unit, positive raw is damped by the line's tier, every axis pays a cross-line
// penalty while the counterpart line is high, and the resulting real delta passes a threshold
// accumulator before it commits. The two endpoints (warmth/patience) never enter this pipeline:
// they are derived, see `refresh_endpoints`. 3.1's scope steering is retired: `AffinityScope` is
// read-side only again.
//
// Design specs: docs/superpowers/specs/2026-08-13-affinity-30-grade-pipeline-design.md,
// 2026-08-14-cross-penalty-by-grade-design.md and 2026-08-16-affinity-40-design.md.

void to_json(Json& j, const AxisGrades& value) {
  j = Json::object();
  j["trust"] = value.trust;
  j["intrigue"] = value.intrigue;
  j["intimacy"] = value.intimacy;
  j["tension"] = value.tension;
}

void from_json(const Json& j, AxisGrades& value) {
  value = read_struct(j, [](Fields& fields) {
    return AxisGrades{
        .trust = fields.required<std::int8_t>("trust"),
        .intrigue = fields.required<std::int8_t>("intrigue"),
        .intimacy = fields.required<std::int8_t>("intimacy"),
        .tension = fields.required<std::int8_t>("tension"),
    };
  });
}

bool PendingDeltas::is_zero() const {
  return trust == 0.0 && intrigue == 0.0 && intimacy == 0.0 && tension == 0.0;
}

void PendingDeltas::clear_line(AffinityLine line) {
  switch (line) {
  case AffinityLine::Bond:
    trust = 0.0;
    intrigue = 0.0;
    break;
  case AffinityLine::Chemistry:
    intimacy = 0.0;
    tension = 0.0;
    break;
  }
}

void to_json(Json& j, const PendingDeltas& value) {
  j = Json::object();
  j["trust"] = value.trust;
  j["intrigue"] = value.intrigue;
  j["intimacy"] = value.intimacy;
  j["tension"] = value.tension;
}

void from_json(const Json& j, PendingDeltas& value) {
  value = read_struct(j, [](Fields& fields) {
    return PendingDeltas{
        .trust = fields.defaulted<double>("trust", 0.0),
        .intrigue = fields.defaulted<double>("intrigue", 0.0),
        .intimacy = fields.defaulted<double>("intimacy", 0.0),
        .tension = fields.defaulted<double>("tension", 0.0),
    };
  });
}

bool CrossPenaltyAssessed::is_zero() const {
  return trust == 0.0 && intrigue == 0.0 && intimacy == 0.0 && tension == 0.0;
}

void to_json(Json& j, const CrossPenaltyAssessed& value) {
  j = Json::object();
  j["trust"] = value.trust;
  j["intrigue"] = value.intrigue;
  j["intimacy"] = value.intimacy;
  j["tension"] = value.tension;
}

void from_json(const Json& j, CrossPenaltyAssessed& value) {
  value = read_struct(j, [](Fields& fields) {
    return CrossPenaltyAssessed{
        .trust = fields.required<double>("trust"),
        .intrigue = fields.required<double>("intrigue"),
        .intimacy = fields.required<double>("intimacy"),
        .tension = fields.required<double>("tension"),
    };
  });
}

GradeTurnOutcome grade_turn(const Affinity& a, const AxisGrades& grades, const AffinityDeltas& rule,
                            const PendingDeltas& pending, double boost, const AffinityTuning& t) {
  return grade_scaled(a, grades, rule, pending, boost, t, 1.0);
}

GradeTurnOutcome grade_weighted(const Affinity& a, const AxisGrades& grades,
                                const PendingDeltas& pending, double boost, const AffinityTuning& t,
                                double weight) {
  return grade_scaled(a, grades, AffinityDeltas(), pending, boost, t, weight);
}

} // namespace eros::core
