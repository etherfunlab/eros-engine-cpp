// SPDX-License-Identifier: MIT
#include "affinity_internal.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/json.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "support/sorted_dump.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace eros::core;

namespace {

// `Option::unwrap` and `Option::expect`.
template <class T> T unwrap(const std::optional<T>& value) {
  if (!value) {
    throw std::logic_error("called `Option::unwrap()` on a `None` value");
  }
  return *value;
}

Uuid uuid_of(std::string_view text) {
  const auto parsed = Uuid::parse(text);
  if (!parsed) {
    throw std::logic_error("test UUID does not parse");
  }
  return *parsed;
}

Json parse(std::string_view text) { return Json::parse(text); }

template <class T> T from_value(const Json& value) { return value.get<T>(); }

// The parts, one after the other.
std::string cat(std::initializer_list<std::string_view> parts) {
  std::string out;
  for (const std::string_view part : parts) {
    out += part;
  }
  return out;
}

// The bytes serde_json prints for `text` read as a `T`.
template <class T> std::string round_trip(std::string_view text) {
  return Json(from_value<T>(parse(text))).dump();
}

Affinity fresh() {
  const Timestamp now = utc_now();
  return Affinity{
      .id = uuid_of("00000000-0000-4000-8000-000000000001"),
      .session_id = uuid_of("00000000-0000-4000-8000-000000000002"),
      .user_id = uuid_of("00000000-0000-4000-8000-000000000003"),
      .instance_id = uuid_of("00000000-0000-4000-8000-000000000004"),
      .warmth = 0.3,
      .trust = 0.2,
      .intrigue = 0.5,
      .intimacy = 0.0,
      .patience = 0.5,
      .tension = 0.1,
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

// `Clone::clone`.
Affinity clone(const Affinity& a) { return a; }

Affinity zeroed() {
  Affinity a = fresh();
  a.warmth = 0.0;
  a.trust = 0.0;
  a.intrigue = 0.0;
  a.intimacy = 0.0;
  a.tension = 0.0;
  return a;
}

GradeTurnOutcome turn(const Affinity& a, AxisGrades grades, AffinityDeltas rule,
                      PendingDeltas pending, double boost, const AffinityTuning& t) {
  return grade_turn(a, grades, rule, pending, boost, t);
}

Affinity line_affinity(double trust, double intrigue, double intimacy, double tension) {
  const Timestamp now = utc_now();
  return Affinity{
      .id = Uuid::nil(),
      .session_id = Uuid::nil(),
      .user_id = Uuid::nil(),
      .instance_id = Uuid::nil(),
      .warmth = 0.3,
      .trust = trust,
      .intrigue = intrigue,
      .intimacy = intimacy,
      .patience = 0.3,
      .tension = tension,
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

std::array<double, 4> line_deltas(const AffinityDeltas& d) {
  return {d.trust, d.intrigue, d.intimacy, d.tension};
}

AxisGrades mixed_grades() {
  return AxisGrades{.trust = 2, .intrigue = -1, .intimacy = 3, .tension = -2};
}

} // namespace

TEST_CASE("affinity::an_unrecorded_affinity_has_the_default_relationship") {
  REQUIRE(Affinity::unrecorded().relationship == Relationship{});
}

TEST_CASE("affinity::an_affinity_json_without_a_relationship_deserializes_to_the_default") {
  Json j = fresh();
  j.erase("relationship");
  const auto a = from_value<Affinity>(j);
  REQUIRE(a.relationship == Relationship{});
}

TEST_CASE("affinity::apply_deltas_clamps_to_valid_ranges") {
  Affinity a = fresh();
  a.apply_deltas(AffinityDeltas{
      .warmth = 5.0, // would push past 1.0
      .trust = -2.0, // would push below 0.0
      .intrigue = 0.1,
      .intimacy = 0.0,
      .patience = 0.0,
      .tension = 0.0,
  });
  REQUIRE(a.warmth == 1.0);
  REQUIRE(a.trust == BOND_FLOOR);
  REQUIRE(std::abs(a.intrigue - 0.6) < 1e-9);
}

TEST_CASE("affinity::warmth_floors_at_zero_like_every_axis") {
  // 4.0: warmth is 0..1 like everything else, no negative band.
  Affinity a = fresh();
  a.apply_deltas(AffinityDeltas{.warmth = -2.0});
  REQUIRE(a.warmth == 0.0);
}

TEST_CASE("affinity::apply_deltas_is_direct_no_smoothing") {
  // A committed delta from grade_turn applies verbatim: 0.3 + 0.15 = 0.45.
  Affinity a = fresh(); // warmth 0.3
  a.apply_deltas(AffinityDeltas{.warmth = 0.15});
  REQUIRE(std::abs(a.warmth - 0.45) < 1e-9);
}

TEST_CASE("affinity::time_decay_reduces_intrigue_softens_tension_leaves_the_rest") {
  Affinity a = fresh();
  a.intrigue = 0.5;
  a.patience = 0.5;
  a.tension = 0.5;
  a.warmth = 0.7;
  a.trust = 0.6;
  a.intimacy = 0.4;
  a.updated_at = utc_now() - Duration::days(10);

  a.apply_time_decay();

  // 10 days * -0.01/day = -0.1
  REQUIRE(std::abs(a.intrigue - 0.4) < 1e-9);
  // 10 days * -0.005/day = -0.05
  REQUIRE(std::abs(a.tension - 0.45) < 1e-9);
  // unchanged: the endpoints' absence handling lives in refresh_endpoints
  REQUIRE(a.patience == 0.5);
  REQUIRE(a.warmth == 0.7);
  REQUIRE(a.trust == 0.6);
  REQUIRE(a.intimacy == 0.4);
}

TEST_CASE("affinity::time_decay_clamps_at_floors") {
  Affinity a = fresh();
  a.intrigue = 0.05;
  a.tension = 0.02;
  a.updated_at = utc_now() - Duration::days(100);

  a.apply_time_decay();

  REQUIRE(a.intrigue == 0.0);
  REQUIRE(a.tension == 0.0);
}

TEST_CASE("affinity::tier_index_boundaries") {
  REQUIRE(tier_index(0.0) == 1);
  REQUIRE(tier_index(0.149) == 1);
  REQUIRE(tier_index(0.15) == 2);
  REQUIRE(tier_index(0.349) == 2);
  REQUIRE(tier_index(0.35) == 3);
  REQUIRE(tier_index(0.619) == 3);
  REQUIRE(tier_index(0.62) == 4);
  REQUIRE(tier_index(0.899) == 4);
  REQUIRE(tier_index(0.9) == 5);
  REQUIRE(tier_index(1.0) == 5);
}

// Rung 1 stays welded to the bottom tier labels, so it cannot drift away from what the rest of the
// system displays. The top rung has a floor of its own, deliberately inside tier 4: a tier-4
// relationship already clears it, well short of the apex. (That the two ladders cannot cross is a
// compile-time assertion beside the constant. Exact cut values are not reachable through the `/3`
// composites in f64, hence values either side rather than on them.)
TEST_CASE("affinity::intimacy_rung_cuts_against_the_tier_ladder") {
  Affinity a = fresh();

  // Both lines at the bottom label: rung 1.
  a.warmth = 0.1;
  a.trust = 0.0;
  a.intrigue = 0.0;
  a.intimacy = 0.0;
  a.tension = 0.0;
  REQUIRE(a.bond_label() == BondLabel::Acquaintance);
  REQUIRE(a.chemistry_label() == ChemistryLabel::Spark);
  REQUIRE(a.intimacy_rung() == 1);

  // Clear of tier 1, short of the top floor: rung 2.
  a.warmth = 0.7;
  a.trust = 0.7;
  a.intrigue = 0.7;
  REQUIRE(a.intimacy_rung() == 2);

  // Past the floor while still tier 4: rung 3 without reaching the apex.
  a.warmth = 0.8;
  a.trust = 0.8;
  a.intrigue = 0.8;
  REQUIRE(a.bond_label() == BondLabel::Confidant);
  REQUIRE(a.intimacy_rung() == 3);
}

// `max` over the two lines: either track alone can unlock.
TEST_CASE("affinity::intimacy_rung_takes_the_further_line") {
  Affinity a = fresh();
  // chemistry = (warmth + intimacy + tension)/3 = 0.95, bond = 0.1
  a.warmth = 0.95;
  a.trust = 0.0;
  a.intrigue = 0.3;
  a.intimacy = 0.95;
  a.tension = 0.95;
  REQUIRE(a.bond_score() < a.chemistry_score());
  REQUIRE(a.intimacy_rung() == 3);
  // Mirror image: bond ahead, chemistry flat.
  a.trust = 0.95;
  a.intrigue = 0.95;
  a.intimacy = 0.0;
  a.tension = 0.0;
  REQUIRE(a.chemistry_score() < a.bond_score());
  REQUIRE(a.intimacy_rung() == 3);
}

// A brand-new session (migration-0029 seed) is rung 1, not an absent value.
TEST_CASE("affinity::intimacy_rung_of_a_seeded_session_is_one") {
  Affinity a = fresh();
  a.warmth = 0.1;
  a.trust = 0.0;
  a.intrigue = 0.0;
  a.intimacy = 0.0;
  a.tension = 0.0;
  REQUIRE(std::fmax(a.bond_score(), a.chemistry_score()) < TIER1_HI);
  REQUIRE(a.intimacy_rung() == 1);
}

TEST_CASE("affinity::patience_band_boundaries") {
  Affinity a = fresh();
  const auto at = [&a](double p) {
    a.patience = p;
    return a.patience_band();
  };
  REQUIRE(at(0.0) == PatienceBand::Low);
  REQUIRE(at(0.349) == PatienceBand::Low);
  REQUIRE(at(0.35) == PatienceBand::Mid); // low -> mid, inclusive
  REQUIRE(at(0.649) == PatienceBand::Mid);
  REQUIRE(at(0.65) == PatienceBand::High); // mid -> high, inclusive
  REQUIRE(at(1.0) == PatienceBand::High);
}

// The band reads the raw axis: moving the composites must not move it.
TEST_CASE("affinity::patience_band_is_independent_of_the_composites") {
  Affinity a = fresh();
  a.patience = 0.2;
  a.warmth = 1.0;
  a.trust = 1.0;
  a.intrigue = 1.0;
  a.intimacy = 1.0;
  a.tension = 1.0;
  REQUIRE(a.intimacy_rung() == 3);
  REQUIRE(a.patience_band() == PatienceBand::Low);
}

TEST_CASE("affinity::labels_map_from_scores") {
  Affinity a = fresh();
  a.warmth = 0.0;
  a.trust = 0.0;
  a.intrigue = 0.0;
  REQUIRE(a.bond_label() == BondLabel::Acquaintance); // bond 0
  a.trust = 0.6;
  a.intrigue = 0.6; // bond = 0.6 -> tier 3
  REQUIRE(a.bond_label() == BondLabel::CloseFriend);
  a.warmth = 0.0;
  a.intimacy = 0.0;
  a.tension = 0.0;
  REQUIRE(a.chemistry_label() == ChemistryLabel::Spark); // chem 0
  a.intimacy = 0.8;
  a.tension = 0.6; // chem = 0.7 -> tier 4
  REQUIRE(a.chemistry_label() == ChemistryLabel::Lover);
  // tier 5 apex
  a.warmth = 1.0;
  a.trust = 1.0;
  a.intrigue = 1.0; // bond = 1.0 -> tier 5
  REQUIRE(a.bond_label() == BondLabel::Soulmate);
  a.intimacy = 1.0;
  a.tension = 1.0; // chem = 1.0 -> tier 5
  REQUIRE(a.chemistry_label() == ChemistryLabel::Beloved);
  REQUIRE(as_key(BondLabel::Soulmate) == "soulmate");
  REQUIRE(as_key(ChemistryLabel::Beloved) == "beloved");
}

TEST_CASE("affinity::label_rank_follows_tier_and_zh_names_each_rung") {
  for (std::int8_t tier = 1; tier <= 5; ++tier) {
    REQUIRE(rank(BondLabel_from_tier(tier)) == tier - 1);
    REQUIRE(rank(ChemistryLabel_from_tier(tier)) == tier - 1);
  }
  std::vector<std::string_view> bond;
  for (std::int8_t t = 1; t <= 5; ++t) {
    bond.push_back(zh(BondLabel_from_tier(t)));
  }
  const std::vector<std::string_view> bond_names{"刚认识", "朋友", "密友", "知己", "灵魂伴侣"};
  REQUIRE(bond == bond_names);
  std::vector<std::string_view> chem;
  for (std::int8_t t = 1; t <= 5; ++t) {
    chem.push_back(zh(ChemistryLabel_from_tier(t)));
  }
  const std::vector<std::string_view> chem_names{"心动", "暧昧", "迷恋", "恋人", "挚爱"};
  REQUIRE(chem == chem_names);
}

TEST_CASE("affinity::negative_tiers_name_their_labels_and_tier_minus_one_borrows_tier_one") {
  REQUIRE(BondLabel_from_tier(-1) == BondLabel::Acquaintance);
  REQUIRE(BondLabel_from_tier(-2) == BondLabel::Dislike);
  REQUIRE(BondLabel_from_tier(-3) == BondLabel::Hatred);
  REQUIRE(ChemistryLabel_from_tier(-1) == ChemistryLabel::Spark);
  REQUIRE(ChemistryLabel_from_tier(-2) == ChemistryLabel::Resentment);
  const std::array<std::string_view, 3> keys{
      as_key(BondLabel::Dislike),
      as_key(BondLabel::Hatred),
      as_key(ChemistryLabel::Resentment),
  };
  const std::array<std::string_view, 3> want_keys{"dislike", "hatred", "resentment"};
  REQUIRE(keys == want_keys);
  const std::array<std::string_view, 3> names{
      zh(BondLabel::Dislike),
      zh(BondLabel::Hatred),
      zh(ChemistryLabel::Resentment),
  };
  const std::array<std::string_view, 3> want_names{"讨厌", "恨", "怨"};
  REQUIRE(names == want_names);
  REQUIRE(rank(BondLabel::Hatred) < rank(BondLabel::Dislike));
  REQUIRE(rank(BondLabel::Dislike) < rank(BondLabel::Acquaintance));
  REQUIRE(rank(ChemistryLabel::Resentment) < rank(ChemistryLabel::Spark));
  REQUIRE(BondLabel_from_score(-0.5) == BondLabel::Hatred);
  REQUIRE(ChemistryLabel_from_score(-0.3) == ChemistryLabel::Resentment);
  // Out of range clamps to the ends of each ladder.
  REQUIRE(BondLabel_from_tier(-9) == BondLabel::Hatred);
  REQUIRE(ChemistryLabel_from_tier(-9) == ChemistryLabel::Resentment);
  REQUIRE(ChemistryLabel_from_tier(-3) == ChemistryLabel::Resentment);
  REQUIRE(BondLabel_from_tier(9) == BondLabel::Soulmate);
}

TEST_CASE("affinity::a_line_below_zero_names_its_label") {
  Affinity a = line_affinity(-0.5, -0.5, -0.3, -0.3);
  REQUIRE(a.bond_label() == BondLabel::Hatred);
  REQUIRE(a.chemistry_label() == ChemistryLabel::Resentment);
  a = line_affinity(-0.2, -0.2, -0.05, -0.05);
  REQUIRE(a.bond_label() == BondLabel::Dislike);
  REQUIRE(a.chemistry_label() == ChemistryLabel::Spark);
}

TEST_CASE("affinity::a_move_between_tier_one_and_minus_one_is_no_label_change") {
  const Affinity above = line_affinity(0.05, 0.05, 0.05, 0.05);
  const Affinity below = line_affinity(-0.05, -0.05, -0.05, -0.05);
  REQUIRE(diff_labels(above, below) == std::nullopt);
  const Affinity deeper = line_affinity(-0.2, -0.2, -0.05, -0.05);
  const TurnLabelChanges moved = unwrap(diff_labels(below, deeper));
  REQUIRE(unwrap(moved.bond).to == "dislike");
  REQUIRE(moved.chemistry == std::nullopt);
}

TEST_CASE("affinity::diff_labels_none_when_no_tier_change") {
  const Affinity a = fresh();
  const Affinity b = clone(a);
  REQUIRE(diff_labels(a, b) == std::nullopt);
}

TEST_CASE("affinity::diff_labels_reports_single_line_change") {
  Affinity before = fresh();
  before.warmth = 0.0;
  before.trust = 0.0;
  before.intrigue = 0.0;
  before.intimacy = 0.0;
  before.tension = 0.0; // bond + chem both tier 1
  Affinity after = before;
  after.trust = 0.6;
  after.intrigue = 0.6; // bond = 0.6 -> tier 3 (close_friend)
  const TurnLabelChanges d = unwrap(diff_labels(before, after));
  const LabelTransition bond = unwrap(d.bond);
  REQUIRE(bond.from == "acquaintance");
  REQUIRE(bond.to == "close_friend");
  REQUIRE(d.chemistry == std::nullopt);
}

// ---- grade pipeline (4.0) ----

// Positive raw is damped by the OWN line's tier; a counterpart line inside the grace zone charges
// no penalty, past it the quadratic ramp starts.
TEST_CASE("affinity::positive_decays_by_own_tier_and_pays_counterpart_ramp") {
  const AffinityTuning t{};
  Affinity a = zeroed();
  a.trust = 0.75;
  a.intrigue = 0.75; // bond = 0.75 -> tier 4; chemistry = 0 -> tier 1
  const GradeTurnOutcome o =
      turn(a, AxisGrades{.trust = 2, .intimacy = 2}, AffinityDeltas(), PendingDeltas(), 1.0, t);
  // trust: own tier 4 -> x0.25 at the bond unit, counterpart chem 0 -> no penalty
  REQUIRE(std::abs(o.committed.trust - (2.0 * t.grade_unit_bond * 0.25)) < 1e-9);
  // intimacy: own tier 1 -> x1.0 at the chem unit, counterpart bond 0.75 ->
  // kappa_chem*((0.40/0.65)^2), charged at 2/4 because the judge graded this
  // axis a 2 (proportional to the applied grade, not a flat toll).
  const double p =
      t.cross_penalty_ratio * t.grade_unit_chem * std::pow(0.40 / 0.65, 2.0) * 2.0 / 4.0;
  REQUIRE(std::abs(o.committed.intimacy - ((2.0 * t.grade_unit_chem) - p)) < 1e-9);
  REQUIRE(std::abs(o.cross_penalty_assessed.intimacy - p) < 1e-9);
  REQUIRE(o.cross_penalty_assessed.trust == 0.0); // counterpart below y0
}

// Changed with proportional charging. Under the old flat toll this case asserted a g1 push netting
// -0.015 against a maxed counterpart while a g2 netted +0.02: the sign flipped between grades,
// which is what made "the judge said up and the meter went down" possible.
//
// Charging in proportion makes rho = g * (D_k*u - kappa*phi(y)/4): the bracket no longer depends on
// the grade, so the outcome's sign always matches the verdict's at this position. The grade sets
// the size, not the direction.
TEST_CASE("affinity::penalty_scales_with_the_grade_so_the_outcome_cannot_flip_between_grades") {
  Affinity a = zeroed();
  a.intimacy = 1.0;
  a.tension = 1.0; // chemistry = 1.0, the counterpart; bond = 0 -> own tier 1
  const AffinityTuning t{};
  const auto at = [&](std::int8_t g) {
    return turn(a, AxisGrades{.trust = g}, AffinityDeltas(), PendingDeltas(), 1.0, t);
  };
  // rho = g*u_bond*(D1 - ratio*phi(1)/4) = g*u_bond*(1 - 5/24): the bracket has no g in it, so
  // honest effort lands and g2 is exactly double g1.
  const double unit_net = t.grade_unit_bond * (1.0 - (t.cross_penalty_ratio / 4.0));
  REQUIRE(std::abs(at(1).committed.trust - unit_net) < 1e-9);
  REQUIRE(std::abs(at(2).committed.trust - (2.0 * unit_net)) < 1e-9);
  REQUIRE(std::abs(at(4).committed.trust - (4.0 * unit_net)) < 1e-9);
  for (std::int8_t g = 1; g <= 4; ++g) {
    REQUIRE(at(g).committed.trust > 0.0);
  }
}

// The double-high lock survives where it is meant to. At own tier 5 the bracket D5*u -
// kappa*phi(y)/4 is genuinely negative once the counterpart passes about 0.800, so every grade nets
// negative, uniformly, not just the cheap ones. "You cannot be both" still holds at the apex; it
// just stopped firing on ordinary mid-relationship turns.
TEST_CASE("affinity::tier_five_against_a_high_counterpart_still_loses_at_every_grade") {
  const AffinityTuning t{};
  Affinity a = zeroed();
  a.trust = 1.0;
  a.intrigue = 1.0; // bond = 1.0, the counterpart
  a.intimacy = 1.0;
  a.tension = 1.0; // chemistry = 1.0 -> own tier 5
                   // rho = g*u_chem*(D5 - ratio*phi(1)/4) = g*u_chem*(0.10 - 5/24) < 0.
  const double unit_net = t.grade_unit_chem * (0.10 - (t.cross_penalty_ratio / 4.0));
  REQUIRE(unit_net < 0.0);
  for (std::int8_t g = 1; g <= 4; ++g) {
    const GradeTurnOutcome o =
        turn(a, AxisGrades{.intimacy = g}, AffinityDeltas(), PendingDeltas(), 1.0, t);
    REQUIRE(std::abs(o.committed.intimacy - (static_cast<double>(g) * unit_net)) < 1e-9);
    REQUIRE(o.committed.intimacy < 0.0);
  }
}

// Negative raw is never damped by tier, and the penalty still stacks on top, now at the grade's
// share rather than the full toll.
TEST_CASE("affinity::negative_skips_decay_and_pays_extra") {
  const AffinityTuning t{};
  Affinity a = zeroed();
  a.intimacy = 1.0;
  a.tension = 1.0; // chemistry = 1.0
  a.trust = 0.9;
  a.intrigue = 0.9; // bond = 0.9 -> tier 5 (own tier must not soften the loss)
  const GradeTurnOutcome o =
      turn(a, AxisGrades{.trust = -2}, AffinityDeltas(), PendingDeltas(), 1.0, t);
  // -2*u_bond*1.5, minus kappa_bond*phi(1.0)*2/4 on top: the penalty reads the grade's MAGNITUDE,
  // so a loss is taxed by how big it is.
  const double p = t.cross_penalty_ratio * t.grade_unit_bond * 2.0 / 4.0;
  const double expect = (-2.0 * t.grade_unit_bond * t.neg_factor) - p;
  REQUIRE(std::abs(o.committed.trust - expect) < 1e-9);
  REQUIRE(std::abs(o.cross_penalty_assessed.trust - p) < 1e-9);
}

// P6: the pipeline charges events, not rent: an all-zero verdict moves nothing no matter how high
// the lines sit, and pending survives intact.
TEST_CASE("affinity::zero_verdict_charges_nothing") {
  Affinity a = zeroed();
  a.warmth = 1.0;
  a.trust = 1.0;
  a.intrigue = 1.0;
  a.intimacy = 1.0;
  a.tension = 1.0;
  const PendingDeltas pending{.trust = 0.02};
  const AffinityTuning t{.delta_threshold = 0.5};
  const GradeTurnOutcome o = turn(a, AxisGrades(), AffinityDeltas(), pending, 1.0, t);
  REQUIRE(o.committed.trust == 0.0);
  REQUIRE(o.committed.warmth == 0.0);
  REQUIRE(std::abs(o.pending.trust - 0.02) < 1e-9);
}

// Rule nudges ride the same decay but never trigger the penalty (only a judge-touched axis pays
// it).
TEST_CASE("affinity::rule_only_delta_decays_but_pays_no_penalty") {
  Affinity a = zeroed();
  a.trust = 0.2;
  a.intrigue = 0.3; // bond = 0.25 -> own tier 2 (decay 0.70)
  a.intimacy = 1.0;
  a.tension = 1.0; // chem 1.0, the counterpart, maximally expensive
  const GradeTurnOutcome o = turn(a, AxisGrades(), AffinityDeltas{.intrigue = 0.02},
                                  PendingDeltas(), 1.0, AffinityTuning{});
  REQUIRE(std::abs(o.committed.intrigue - (0.7 * 0.02)) < 1e-9);
}

// The decision-doc threshold example, verbatim: theta=0.5, real scores 0.1 / 0.2 / 0.3 per turn ->
// committed deltas 0 / 0 / 0.6.
TEST_CASE("affinity::threshold_accumulates_until_it_clears") {
  const Affinity a = zeroed(); // trust stays 0 (nothing commits), so tier stays 1 and D=1
  const AffinityTuning t{.delta_threshold = 0.5};
  PendingDeltas pending{};
  std::vector<double> committed;
  for (const double r : {0.1, 0.2, 0.3}) {
    const GradeTurnOutcome o = turn(a, AxisGrades(), AffinityDeltas{.trust = r}, pending, 1.0, t);
    committed.push_back(o.committed.trust);
    pending = o.pending;
  }
  REQUIRE(committed[0] == 0.0);
  REQUIRE(committed[1] == 0.0);
  REQUIRE(std::abs(committed[2] - 0.6) < 1e-9);
  REQUIRE(pending.is_zero());
}

// Signed accumulation: opposite-sign real scores cancel inside the gate, and a cancelled balance
// neither commits nor lingers.
TEST_CASE("affinity::threshold_gate_cancels_opposite_signs") {
  const Affinity a = zeroed();
  const AffinityTuning t{.delta_threshold = 0.5};
  const GradeTurnOutcome o =
      turn(a, AxisGrades(), AffinityDeltas{.trust = -0.1}, PendingDeltas{.trust = 0.1}, 1.0, t);
  REQUIRE(o.committed.trust == 0.0);
  REQUIRE(o.pending.trust == 0.0); // +0.1 pending - 0.1 real cancels out
}

// Demo boost multiplies positive raw only; losses stay full price.
TEST_CASE("affinity::demo_boost_is_positive_only") {
  const AffinityTuning t{};
  const Affinity a = zeroed();
  const GradeTurnOutcome o =
      turn(a, AxisGrades{.trust = 1, .intimacy = -1}, AffinityDeltas(), PendingDeltas(), 1.4, t);
  REQUIRE(std::abs(o.committed.trust - (1.4 * t.grade_unit_bond)) < 1e-9);
  REQUIRE(std::abs(o.committed.intimacy - (-t.grade_unit_chem * t.neg_factor)) < 1e-9);
}

// The endpoints left the pipeline: a rule patience delta (there are none in production any more)
// is discarded, and raw/committed report 0.0 on both endpoint fields: deriving them is
// `refresh_endpoints`' job.
TEST_CASE("affinity::endpoint_fields_are_inert_in_the_pipeline") {
  const Affinity a = zeroed();
  const GradeTurnOutcome o = turn(a, AxisGrades(), AffinityDeltas{.warmth = 0.5, .patience = -0.02},
                                  PendingDeltas(), 1.0, AffinityTuning{});
  REQUIRE(o.raw.warmth == 0.0);
  REQUIRE(o.committed.warmth == 0.0);
  REQUIRE(o.raw.patience == 0.0);
  REQUIRE(o.committed.patience == 0.0);
}

// Out-of-range grades clamp instead of scaling: the judge cannot mint more than a +-4 verdict no
// matter what it emits.
TEST_CASE("affinity::grades_clamp_to_plus_minus_four") {
  const AffinityTuning t{};
  const Affinity a = zeroed();
  const GradeTurnOutcome o =
      turn(a, AxisGrades{.trust = 9, .intimacy = -9}, AffinityDeltas(), PendingDeltas(), 1.0, t);
  REQUIRE(std::abs(o.committed.trust - (4.0 * t.grade_unit_bond)) < 1e-9);
  REQUIRE(std::abs(o.committed.intimacy - (-4.0 * t.grade_unit_chem * t.neg_factor)) < 1e-9);
}

TEST_CASE("affinity::diff_labels_reports_both_lines") {
  Affinity before = fresh();
  before.warmth = 0.0;
  before.trust = 0.0;
  before.intrigue = 0.0;
  before.intimacy = 0.0;
  before.tension = 0.0;
  Affinity after = before;
  after.trust = 0.6;
  after.intrigue = 0.6; // bond = 0.6 -> tier 3 (close_friend)
  after.intimacy = 0.5;
  after.tension = 0.5; // chem = 0.5 -> tier 3 (crush)
  const TurnLabelChanges d = unwrap(diff_labels(before, after));
  REQUIRE(unwrap(d.bond).to == "close_friend");
  REQUIRE(unwrap(d.chemistry).to == "crush");
}

// ---- Endpoint derivation (4.0) ----

TEST_CASE("affinity::endpoint_boost_anchors") {
  // B(PIVOT)=1 exactly; B(1)=B_MAX; B(0)=1-0.35*10/13.
  REQUIRE(std::abs(endpoint_boost(0.35) - 1.0) < 1e-12);
  REQUIRE(std::abs(endpoint_boost(1.0) - 1.5) < 1e-12);
  REQUIRE(std::abs(endpoint_boost(0.0) - (1.0 - (0.35 * 10.0 / 13.0))) < 1e-12);
}

TEST_CASE("affinity::endpoint_value_exact_ceiling_and_ranges") {
  // Level 3 x counterpart 1 x decay 1 = exactly 1.0 (no clamp doing work).
  REQUIRE(std::abs(endpoint_value(3, 1.0, 1.0, 0.2) - 1.0) < 1e-9);
  // Level ranges at decay=1: L2 in [0.2436, 0.5], L3 in [0.4872, 1.0].
  REQUIRE(std::abs(endpoint_value(2, 0.0, 1.0, 0.2) -
                   ((1.0 / 3.0) * (1.0 - (0.35 * 10.0 / 13.0)))) < 1e-9);
  REQUIRE(std::abs(endpoint_value(2, 1.0, 1.0, 0.2) - 0.5) < 1e-9);
  REQUIRE(std::abs(endpoint_value(3, 0.0, 1.0, 0.2) -
                   ((2.0 / 3.0) * (1.0 - (0.35 * 10.0 / 13.0)))) < 1e-9);
}

TEST_CASE("affinity::endpoint_floor_only_acts_on_level_one") {
  // Level 1: value = phi*x (base 0, floor carries it).
  REQUIRE(std::abs(endpoint_value(1, 0.9, 1.0, 0.2) - 0.18) < 1e-9);
  REQUIRE(std::abs(endpoint_value(1, 0.0, 1.0, 0.2) - 0.0) < 1e-9);
  // Level 2 at ANY counterpart beats the floor: phi*x <= 0.2 < 0.2436 <= base*B.
  for (const double x : {0.0, 0.35, 0.7, 1.0}) {
    const double with_floor = endpoint_value(2, x, 1.0, 0.2);
    const double without = endpoint_value(2, x, 1.0, 0.0);
    REQUIRE(std::abs(with_floor - without) < 1e-12);
  }
}

TEST_CASE("affinity::endpoint_level_out_of_range_clamps") {
  // Defensive: a stored 0 or 7 behaves as the nearest valid level.
  REQUIRE(endpoint_value(0, 0.5, 1.0, 0.2) == endpoint_value(1, 0.5, 1.0, 0.2));
  REQUIRE(endpoint_value(7, 0.5, 1.0, 0.2) == endpoint_value(3, 0.5, 1.0, 0.2));
}

TEST_CASE("affinity::composites_are_two_axis_means") {
  Affinity a = fresh();
  a.warmth = 1.0; // must NOT leak into either line any more
  a.trust = 0.4;
  a.intrigue = 0.6;
  a.intimacy = 0.3;
  a.tension = 0.2;
  REQUIRE(std::abs(a.bond_score() - 0.5) < 1e-9);
  REQUIRE(std::abs(a.chemistry_score() - 0.25) < 1e-9);
}

TEST_CASE("affinity::refresh_endpoints_tsundere_quadrant") {
  // Low bond x high chem => low patience x high warmth, from one verdict pair.
  const AffinityTuning t{};
  Affinity a = fresh();
  a.trust = 0.1;
  a.intrigue = 0.1; // bond = 0.1
  a.intimacy = 0.9;
  a.tension = 0.9; // chem = 0.9
  a.warmth_grade = 3;
  a.patience_grade = 3;
  a.updated_at = utc_now(); // decay ~ 1
  a.refresh_endpoints(t);
  // warmth = 2/3 * B(0.9) = 2/3 * 1.4231 ~ 0.949
  REQUIRE(std::abs(a.warmth - ((2.0 / 3.0) * (1.0 + ((10.0 / 13.0) * 0.55)))) < 1e-6);
  // patience = 2/3 * B(0.1) = 2/3 * 0.8077 ~ 0.538
  REQUIRE(std::abs(a.patience - ((2.0 / 3.0) * (1.0 - ((10.0 / 13.0) * 0.25)))) < 1e-6);
  REQUIRE(a.warmth > a.patience); // tsundere: warm but impatient
}

TEST_CASE("affinity::time_decay_no_longer_drifts_patience_up") {
  Affinity a = fresh();
  a.patience = 0.4;
  a.updated_at = utc_now() - Duration::days(10);
  a.apply_time_decay();
  // patience drift retired; endpoint decay owns absence now
  REQUIRE(std::abs(a.patience - 0.4) < 1e-12);
}

TEST_CASE("affinity::per_line_units_and_ratio_kappa") {
  // A +2 trust grade at tier 1, no counterpart pressure, no gate: committed = 2 * u_bond *
  // decay(tier1)=1.0. Same grade on intimacy -> 2*u_chem.
  const AffinityTuning t{};
  Affinity a = fresh();
  a.warmth = 0.0;
  a.trust = 0.0;
  a.intrigue = 0.0;
  a.intimacy = 0.0;
  a.tension = 0.0;
  const AxisGrades g{.trust = 2, .intrigue = 0, .intimacy = 2, .tension = 0};
  const GradeTurnOutcome out = grade_turn(a, g, AffinityDeltas(), PendingDeltas(), 1.0, t);
  REQUIRE(std::abs(out.committed.trust - (2.0 * t.grade_unit_bond)) < 1e-9);
  REQUIRE(std::abs(out.committed.intimacy - (2.0 * t.grade_unit_chem)) < 1e-9);
  REQUIRE(out.committed.warmth == 0.0);
  REQUIRE(out.committed.patience == 0.0);
}

TEST_CASE("affinity::break_even_position_is_unit_invariant") {
  // kappa = ratio*u => phi(y*) = 4*D_k/ratio: the double-high wall cannot move with the unit.
  // Verify by scanning for the sign flip of a +1 intimacy grade at chem tier 5, under two very
  // different chem units.
  AffinityTuning t1{};
  AffinityTuning t2{};
  t1.grade_unit_chem = 0.0266;
  t2.grade_unit_chem = 0.10;
  const auto y_star = [](const AffinityTuning& t) -> std::optional<double> {
    Affinity a = fresh();
    a.warmth = 0.0;
    a.intimacy = 1.0;
    a.tension = 0.9; // own line (chem) tier 5
    for (int i = 0; i <= 1000; ++i) {
      const double y = static_cast<double>(i) / 1000.0;
      Affinity b = a;
      b.trust = y;
      b.intrigue = y; // counterpart bond = y
      const AxisGrades g{.trust = 0, .intrigue = 0, .intimacy = 1, .tension = 0};
      const GradeTurnOutcome out = grade_turn(b, g, AffinityDeltas(), PendingDeltas(), 1.0, t);
      if (out.committed.intimacy < 0.0) {
        return y;
      }
    }
    return std::nullopt;
  };
  const std::optional<double> y1 = y_star(t1);
  REQUIRE(y1.has_value()); // a break-even must exist at tier 5
  // kappa tied to unit => wall does not move with the unit
  REQUIRE(y1 == y_star(t2));
}

TEST_CASE("affinity::tier_drop_target_lands_exactly_one_tier_down_at_every_edge") {
  for (const double score : {0.15, 0.349999, 0.35, 0.619999, 0.62, 0.899999, 0.9, 0.95, 1.0}) {
    const double t = tier_drop_target(AffinityLine::Chemistry, score);
    REQUIRE(tier_index(t) == tier_index(score) - 1);
  }
}

TEST_CASE("affinity::tier_drop_target_keeps_the_relative_position") {
  // 0.80 sits at 0.18/0.28 of tier 4; the same fraction of tier 3.
  const double expect = 0.35 + ((0.18 / 0.28) * 0.27);
  REQUIRE(std::abs(tier_drop_target(AffinityLine::Chemistry, 0.80) - expect) < 1e-9);
}

TEST_CASE("affinity::drop_line_tier_scales_both_axes_of_the_line_and_keeps_their_ratio") {
  const Affinity before = line_affinity(0.5, 0.4, 0.9, 0.7); // chemistry 0.80, tier 4
  Affinity after = before;
  after.drop_line_tier(before, AffinityLine::Chemistry);
  REQUIRE(std::abs(after.chemistry_score() - tier_drop_target(AffinityLine::Chemistry, 0.80)) <
          1e-9);
  REQUIRE(std::abs((after.intimacy / after.tension) - (0.9 / 0.7)) < 1e-9);
  REQUIRE(after.chem_tier() == 3);
  REQUIRE(after.trust == 0.5); // bond untouched
  REQUIRE(after.intrigue == 0.4);
}

TEST_CASE("affinity::drop_line_tier_reads_the_before_snapshot_not_self") {
  const Affinity before = line_affinity(0.5, 0.4, 0.9, 0.7);
  Affinity after = before;
  // This turn's grades already pushed the line up; the drop replaces it.
  after.intimacy = 1.0;
  after.tension = 1.0;
  after.drop_line_tier(before, AffinityLine::Chemistry);
  REQUIRE(std::abs(after.chemistry_score() - tier_drop_target(AffinityLine::Chemistry, 0.80)) <
          1e-9);
}

TEST_CASE("affinity::drop_line_tier_lands_one_tier_down_across_the_range") {
  // Uneven axis splits, every hundredth of the line from tier 2 up.
  double s = 0.16;
  while (s <= 1.0) {
    const double a = std::fmin(s * 1.3, 1.0);
    const double b = std::fmax((2.0 * s) - a, 0.0);
    const Affinity before = line_affinity(0.0, 0.0, a, b);
    Affinity after = before;
    after.drop_line_tier(before, AffinityLine::Chemistry);
    REQUIRE(after.chem_tier() == before.chem_tier() - 1);
    s += 0.01;
  }
}

// Spec 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md
// §2.
TEST_CASE("affinity::a_break_up_lands_chemistry_in_the_middle_of_tier_minus_one") {
  REQUIRE(BREAK_UP_CHEMISTRY == -0.075);
  // Tiers 5, 3 and 1, uneven splits, and a line at exactly zero.
  const std::array<std::pair<double, double>, 4> splits{
      {{1.0, 0.9}, {0.6, 0.3}, {0.14, 0.02}, {0.1, -0.1}},
  };
  for (const auto& [intimacy, tension] : splits) {
    const Affinity before = line_affinity(0.5, 0.3, intimacy, tension);
    Affinity after = before;
    REQUIRE(after.break_up_chemistry());
    REQUIRE(after.intimacy == -0.075);
    REQUIRE(after.tension == -0.075);
    REQUIRE(after.chem_tier_signed() == -1);
    REQUIRE(after.chem_tier() == 1); // tier -1 reads as tier 1
    REQUIRE(after.trust == 0.5);     // bond stays
    REQUIRE(after.intrigue == 0.3);
    REQUIRE(after.warmth_grade == before.warmth_grade);
    REQUIRE(after.patience_grade == before.patience_grade);
  }
}

TEST_CASE("affinity::a_break_up_leaves_a_chemistry_score_below_zero_alone") {
  // Tier -1 above and below the landing point, tier -2, the floor.
  const std::array<std::pair<double, double>, 4> splits{
      {{-0.01, -0.03}, {-0.2, 0.0}, {-0.3, -0.2}, {-0.35, -0.35}},
  };
  for (const auto& [intimacy, tension] : splits) {
    const Affinity before = line_affinity(0.5, 0.3, intimacy, tension);
    Affinity after = before;
    REQUIRE(!after.break_up_chemistry());
    REQUIRE(after == before);
  }
}

TEST_CASE("affinity::tier_raise_target_mirrors_the_drop") {
  // tier 2 = [0.15, 0.35): 25% in -> 25% into tier 3 = [0.35, 0.62)
  REQUIRE(std::abs(tier_raise_target(0.20) - (0.35 + (0.25 * 0.27))) < 1e-9);
  REQUIRE(tier_index(tier_raise_target(0.0)) == 2);
  REQUIRE(tier_raise_target(0.95) == 1.0); // tier 5 is bounded by the clamp only
}

TEST_CASE("affinity::tier_raise_target_lands_exactly_one_tier_up_at_every_edge") {
  for (const double score : {0.0, 0.149999, 0.15, 0.349999, 0.35, 0.619999, 0.62, 0.899999}) {
    const double t = tier_raise_target(score);
    REQUIRE(tier_index(t) == tier_index(score) + 1);
  }
}

TEST_CASE("affinity::cap_line_shift_holds_a_rise_to_one_tier") {
  const Affinity before = line_affinity(0.2, 0.2, 0.3, 0.1); // bond 0.20, tier 2
  Affinity after = before;
  // trust +0.8, intrigue +0.4: bond 0.80, tier 4.
  after.trust = 1.0;
  after.intrigue = 0.6;
  REQUIRE(after.bond_tier() == 4);

  REQUIRE(after.cap_line_shift(before, AffinityLine::Bond));

  const double target = tier_raise_target(0.20);
  REQUIRE(std::abs(after.bond_score() - target) < 1e-9);
  REQUIRE(after.bond_tier() == 3);
  // Both axes moved by one ratio of their own deltas: the 2:1 split holds.
  const double dt = after.trust - 0.2;
  const double di = after.intrigue - 0.2;
  REQUIRE(std::abs((dt / di) - 2.0) < 1e-9);
  REQUIRE(std::abs(dt - (0.8 * (target - 0.2) / 0.6)) < 1e-9);
  // the other line is not this call's business
  REQUIRE(after.intimacy == 0.3);
  REQUIRE(after.tension == 0.1);
}

TEST_CASE("affinity::cap_line_shift_holds_a_fall_to_one_tier") {
  const Affinity before = line_affinity(0.2, 0.2, 0.0, 0.0); // bond 0.20, tier 2
  Affinity after = before;
  after.trust = 0.0;
  after.intrigue = 0.0;

  // Falling to 0.0 is further than one tier: it stops at the drop target.
  REQUIRE(after.cap_line_shift(before, AffinityLine::Bond));
  REQUIRE(std::abs(after.bond_score() - tier_drop_target(AffinityLine::Bond, 0.20)) < 1e-9);
  REQUIRE(after.bond_tier() == 1);
  REQUIRE(std::abs(after.trust - after.intrigue) < 1e-12);
}

TEST_CASE("affinity::cap_line_shift_leaves_a_shift_inside_the_band_alone") {
  const Affinity before = line_affinity(0.2, 0.2, 0.2, 0.2);
  // Up within the tier above, down within the tier below, and no change.
  const std::array<std::pair<double, double>, 4> shifts{
      {{0.4, 0.4}, {0.1, 0.1}, {0.2, 0.2}, {0.5, 0.3}},
  };
  for (const auto& [trust, intrigue] : shifts) {
    Affinity after = before;
    after.trust = trust;
    after.intrigue = intrigue;
    const Affinity snapshot = after;
    REQUIRE(!after.cap_line_shift(before, AffinityLine::Bond));
    REQUIRE(after == snapshot); // nothing changes
  }
}

TEST_CASE("affinity::cap_line_shift_works_the_chemistry_line_and_edge_tiers") {
  // Chemistry, tier 5: bounded by the clamp, never above the raise target.
  const Affinity before = line_affinity(0.0, 0.0, 0.92, 0.92);
  Affinity after = before;
  after.intimacy = 1.0;
  after.tension = 1.0;
  REQUIRE(!after.cap_line_shift(before, AffinityLine::Chemistry));
  // A fall from tier 5 stops one tier down.
  after.intimacy = 0.0;
  after.tension = 0.0;
  REQUIRE(after.cap_line_shift(before, AffinityLine::Chemistry));
  REQUIRE(after.chem_tier() == 4);
  REQUIRE(std::abs(after.chemistry_score() - tier_drop_target(AffinityLine::Chemistry, 0.92)) <
          1e-9);
  REQUIRE(after.trust == 0.0);
  REQUIRE(after.intrigue == 0.0);
  // A tier-1 line rises into tier 2 and no further.
  const Affinity low = line_affinity(0.0, 0.0, 0.05, 0.05);
  Affinity up = low;
  up.intimacy = 0.9;
  up.tension = 0.9;
  REQUIRE(up.cap_line_shift(low, AffinityLine::Chemistry));
  REQUIRE(up.chem_tier() == 2);
}

TEST_CASE("affinity::grade_weighted_is_grade_turn_times_weight") {
  // Bond tier 4 against chemistry tier 5: the cross penalty is live.
  const Affinity a = line_affinity(0.8, 0.8, 0.95, 0.95);
  const AffinityTuning t{};
  const PendingDeltas pending{};
  const AxisGrades grades = mixed_grades();
  const GradeTurnOutcome base = grade_turn(a, grades, AffinityDeltas(), pending, 1.0, t);
  const GradeTurnOutcome one = grade_weighted(a, grades, pending, 1.0, t, 1.0);
  const GradeTurnOutcome three = grade_weighted(a, grades, pending, 1.0, t, 3.0);

  const auto axes = [](const GradeTurnOutcome& o) { return line_deltas(o.committed); };
  const auto pens = [](const GradeTurnOutcome& o) {
    const CrossPenaltyAssessed& p = o.cross_penalty_assessed;
    return std::array<double, 4>{p.trust, p.intrigue, p.intimacy, p.tension};
  };
  REQUIRE(axes(one) == axes(base));
  REQUIRE(pens(one) == pens(base));
  const auto base_axes = axes(base);
  const auto base_pens = pens(base);
  REQUIRE(std::ranges::all_of(base_axes, [](double c) { return c != 0.0; }));
  REQUIRE(std::ranges::any_of(base_pens, [](double p) { return p > 0.0; })); // penalty is live
  for (std::size_t i = 0; i < 4; ++i) {
    REQUIRE(std::abs(axes(three)[i] - (3.0 * axes(base)[i])) < 1e-12);
    REQUIRE(std::abs(pens(three)[i] - (3.0 * pens(base)[i])) < 1e-12);
  }
  REQUIRE(line_deltas(one.raw) == line_deltas(base.raw));
  for (std::size_t i = 0; i < 4; ++i) {
    const double r1 = line_deltas(base.raw)[i];
    const double r3 = line_deltas(three.raw)[i];
    REQUIRE(std::abs(r3 - (3.0 * r1)) < 1e-12); // raw is the weighted raw
  }
}

TEST_CASE("affinity::grade_weighted_scales_before_the_threshold_gate") {
  const Affinity a = zeroed();
  const AffinityTuning t{.delta_threshold = 0.1};
  const AxisGrades grades{.trust = 1};
  const PendingDeltas pending{};
  // One grade step is 0.0786: under the gate on a turn, over it at x3.
  const GradeTurnOutcome held = grade_weighted(a, grades, pending, 1.0, t, 1.0);
  REQUIRE(held.committed.trust == 0.0);
  REQUIRE(held.pending.trust > 0.0);
  const GradeTurnOutcome through = grade_weighted(a, grades, pending, 1.0, t, 3.0);
  REQUIRE(std::abs(through.committed.trust - (3.0 * 0.0786)) < 1e-9);
  REQUIRE(through.pending.trust == 0.0);
}

TEST_CASE("affinity::grade_weighted_of_zero_weight_commits_nothing") {
  const Affinity a = line_affinity(0.8, 0.8, 0.95, 0.95);
  const AffinityTuning t{};
  const GradeTurnOutcome o = grade_weighted(a, mixed_grades(), PendingDeltas(), 1.0, t, 0.0);
  const std::array<double, 4> zero{0.0, 0.0, 0.0, 0.0};
  REQUIRE(line_deltas(o.committed) == zero);
  REQUIRE(o.cross_penalty_assessed.is_zero());
}

TEST_CASE("affinity::activity_weight_caps_turns_per_duration") {
  const AffinityTuning t{};
  REQUIRE(t.activity_weight(1, DateDuration::Short) == 0.25);
  REQUIRE(t.activity_weight(40, DateDuration::Short) == 3.0);
  REQUIRE(t.activity_weight(40, DateDuration::Mid) == 8.0);
  REQUIRE(t.activity_weight(0, DateDuration::Mid) == 0.0);
}

TEST_CASE("affinity::pending_clear_line_zeroes_only_that_line") {
  PendingDeltas p{.trust = 0.1, .intrigue = 0.2, .intimacy = 0.3, .tension = 0.4};
  p.clear_line(AffinityLine::Chemistry);
  REQUIRE(p.intimacy == 0.0);
  REQUIRE(p.tension == 0.0);
  REQUIRE(p.trust == 0.1);
  REQUIRE(p.intrigue == 0.2);
}

TEST_CASE("affinity::endpoint_time_decay_linear_with_floor") {
  REQUIRE(std::abs(endpoint_time_decay(0.0, 0.02, 0.5) - 1.0) < 1e-12);
  REQUIRE(std::abs(endpoint_time_decay(7.0, 0.02, 0.5) - 0.86) < 1e-12);
  REQUIRE(std::abs(endpoint_time_decay(25.0, 0.02, 0.5) - 0.5) < 1e-12);
  REQUIRE(std::abs(endpoint_time_decay(60.0, 0.02, 0.5) - 0.5) < 1e-12);
  REQUIRE(std::abs(endpoint_time_decay(-3.0, 0.02, 0.5) - 1.0) < 1e-12); // clock skew -> no decay
}

// ---- negative tiers (5.1) ----

TEST_CASE("affinity::signed_tier_boundaries_below_zero") {
  const std::array<std::pair<double, int>, 7> cases{
      {
          {0.0, 1},
          {-1e-9, -1},
          {-0.15, -1},
          {-0.150001, -2},
          {-0.35, -2},
          {-0.350001, -3},
          {-0.62, -3},
      },
  };
  for (const auto& [score, tier] : cases) {
    REQUIRE(signed_tier(score) == tier);
  }
  for (const double s : {0.0, 0.149999, 0.15, 0.35, 0.62, 0.9, 1.0}) {
    REQUIRE(signed_tier(s) == static_cast<std::int8_t>(tier_index(s)));
  }
}

TEST_CASE("affinity::tier_index_reads_every_negative_tier_as_one") {
  for (const double s : {-1e-9, -0.2, -0.5, -0.62}) {
    REQUIRE(tier_index(s) == 1);
  }
}

TEST_CASE("affinity::axes_and_lines_clamp_to_their_line_floor") {
  Affinity a = fresh();
  a.apply_deltas(AffinityDeltas{
      .warmth = -5.0,
      .trust = -5.0,
      .intrigue = -5.0,
      .intimacy = -5.0,
      .patience = -5.0,
      .tension = -5.0,
  });
  REQUIRE(a.trust == BOND_FLOOR);
  REQUIRE(a.intrigue == BOND_FLOOR);
  REQUIRE(a.intimacy == CHEM_FLOOR);
  REQUIRE(a.tension == CHEM_FLOOR);
  REQUIRE(a.warmth == 0.0);
  REQUIRE(a.patience == 0.0);
  REQUIRE(a.bond_score() == BOND_FLOOR);
  REQUIRE(a.chemistry_score() == CHEM_FLOOR);
  REQUIRE(a.bond_tier_signed() == -3);
  REQUIRE(a.chem_tier_signed() == -2);
  REQUIRE(a.bond_tier() == 1);
  REQUIRE(a.chem_tier() == 1);
}

TEST_CASE("affinity::a_negative_grade_on_an_axis_at_zero_lowers_its_line") {
  Affinity a = line_affinity(0.0, 0.4, 0.0, 0.0);
  a.apply_deltas(AffinityDeltas{.trust = -0.1});
  REQUIRE(std::abs(a.trust + 0.1) < 1e-12);
  REQUIRE(std::abs(a.bond_score() - 0.15) < 1e-12);
}

TEST_CASE("affinity::time_decay_cools_positive_axes_to_zero_and_leaves_negative_ones") {
  Affinity a = line_affinity(-0.3, -0.2, -0.1, -0.25);
  a.updated_at = utc_now() - Duration::days(10);
  a.apply_time_decay();
  REQUIRE(a.trust == -0.3);
  REQUIRE(a.intrigue == -0.2);
  REQUIRE(a.intimacy == -0.1);
  REQUIRE(a.tension == -0.25);
}

TEST_CASE("affinity::both_lines_negative_is_rung_one") {
  REQUIRE(line_affinity(-0.5, -0.5, -0.3, -0.3).intimacy_rung() == 1);
}

TEST_CASE(
    "affinity::a_negative_counterpart_charges_no_cross_penalty_and_growth_below_zero_is_tier_one") {
  const Affinity a = line_affinity(-0.5, -0.5, -0.3, -0.3);
  const AffinityTuning t{};
  const AxisGrades g{.trust = 2, .intrigue = 0, .intimacy = 2, .tension = 0};
  const GradeTurnOutcome out = grade_turn(a, g, AffinityDeltas(), PendingDeltas(), 1.0, t);
  REQUIRE(out.cross_penalty_assessed.is_zero());
  REQUIRE(std::abs(out.committed.trust - (2.0 * t.grade_unit_bond * t.tier_decay[0])) < 1e-12);
  REQUIRE(std::abs(out.committed.intimacy - (2.0 * t.grade_unit_chem * t.tier_decay[0])) < 1e-12);
}

TEST_CASE("affinity::endpoints_over_a_negative_counterpart_match_the_spec_table") {
  // spec §5.5: boost, level-2 and level-3 reads at the two floors
  const std::array<std::array<double, 4>, 2> rows{
      {{-0.35, 0.462, 0.154, 0.308}, {-0.62, 0.254, 0.085, 0.169}},
  };
  for (const auto& [x, boost, l2, l3] : rows) {
    REQUIRE(std::abs(endpoint_boost(x) - boost) < 1e-3);
    REQUIRE(std::abs(endpoint_value(2, x, 1.0, 0.2) - l2) < 1e-3);
    REQUIRE(std::abs(endpoint_value(3, x, 1.0, 0.2) - l3) < 1e-3);
    REQUIRE(endpoint_value(1, x, 1.0, 0.2) == 0.0);
  }
}

TEST_CASE("affinity::tier_drop_target_from_tier_one_lands_in_tier_minus_one_at_the_same_position") {
  // 0.10 sits at 2/3 of [0, 0.15); 2/3 of [-0.15, 0) is -0.05
  REQUIRE(std::abs(tier_drop_target(AffinityLine::Bond, 0.10) + 0.05) < 1e-9);
  REQUIRE(signed_tier(tier_drop_target(AffinityLine::Bond, 0.0)) == -1);
}

TEST_CASE("affinity::tier_drop_target_at_the_bottom_tier_is_the_line_floor") {
  REQUIRE(tier_drop_target(AffinityLine::Bond, -0.5) == BOND_FLOOR);
  REQUIRE(tier_drop_target(AffinityLine::Chemistry, -0.2) == CHEM_FLOOR);
}

TEST_CASE("affinity::refusals_from_zero_reach_each_floor_in_spec_counts") {
  // spec §4.3: three refusals take bond to its floor, two take chemistry
  Affinity a = line_affinity(0.0, 0.0, 0.0, 0.0);
  std::vector<std::int8_t> bonds;
  std::vector<std::int8_t> chems;
  for (int i = 0; i < 3; ++i) {
    const Affinity before = a;
    a.drop_line_tier(before, AffinityLine::Bond);
    a.drop_line_tier(before, AffinityLine::Chemistry);
    bonds.push_back(a.bond_tier_signed());
    chems.push_back(a.chem_tier_signed());
  }
  const std::vector<std::int8_t> want_bonds{-1, -2, -3};
  const std::vector<std::int8_t> want_chems{-1, -2, -2};
  REQUIRE(bonds == want_bonds);
  REQUIRE(chems == want_chems);
  REQUIRE(a.chemistry_score() == CHEM_FLOOR);
}

TEST_CASE("affinity::drop_line_tier_lands_one_signed_tier_down_across_the_whole_range") {
  for (const AffinityLine line : {AffinityLine::Bond, AffinityLine::Chemistry}) {
    const double lo = floor(line);
    const double hi = 1.0;
    double s = lo;
    while (s <= 1.0) {
      for (const double split : {0.0, 0.3, 0.9}) {
        // uneven axes with mean s, each inside [floor, 1]
        const double a = std::clamp(s + (split * std::fmin(hi - s, s - lo)), lo, hi);
        const double b = std::clamp((2.0 * s) - a, lo, hi);
        const Affinity before = line == AffinityLine::Bond ? line_affinity(a, b, 0.0, 0.0)
                                                           : line_affinity(0.0, 0.0, a, b);
        Affinity after = before;
        after.drop_line_tier(before, line);
        std::int8_t t0 = 0;
        std::int8_t t1 = 0;
        std::pair<double, double> axes;
        if (line == AffinityLine::Bond) {
          t0 = before.bond_tier_signed();
          t1 = after.bond_tier_signed();
          axes = {after.trust, after.intrigue};
        } else {
          t0 = before.chem_tier_signed();
          t1 = after.chem_tier_signed();
          axes = {after.intimacy, after.tension};
        }
        std::int8_t want = 0;
        if (t0 == bottom_tier(line)) {
          want = t0;
        } else if (t0 == 1) {
          want = -1;
        } else {
          want = static_cast<std::int8_t>(t0 - 1);
        }
        REQUIRE(t1 == want);
        for (const double v : {axes.first, axes.second}) {
          REQUIRE((lo <= v && v <= 1.0));
        }
      }
      s += 0.01;
    }
  }
}

TEST_CASE("affinity::a_drop_that_stays_above_zero_keeps_scaling_both_axes") {
  // today's result, unchanged: chemistry 0.80 -> tier 3, axis ratio kept
  const Affinity before = line_affinity(0.5, 0.4, 0.9, 0.7);
  Affinity after = before;
  after.drop_line_tier(before, AffinityLine::Chemistry);
  REQUIRE(std::abs(after.chemistry_score() - tier_drop_target(AffinityLine::Chemistry, 0.80)) <
          1e-9);
  REQUIRE(std::abs((after.intimacy / after.tension) - (0.9 / 0.7)) < 1e-9);
}

TEST_CASE("affinity::tier_raise_target_from_tier_minus_one_lands_in_tier_one") {
  // -0.05 sits at 2/3 of [-0.15, 0); 2/3 of [0, 0.15) is 0.10
  REQUIRE(std::abs(tier_raise_target(-0.05) - 0.10) < 1e-9);
  REQUIRE(signed_tier(tier_raise_target(-0.5)) == -2);
}

TEST_CASE("affinity::cap_line_shift_holds_one_tier_across_zero_and_rests_at_the_floor") {
  const Affinity before = line_affinity(0.05, 0.05, 0.0, 0.0); // bond 0.05, tier 1
  Affinity after = line_affinity(-0.6, -0.6, 0.0, 0.0);
  REQUIRE(after.cap_line_shift(before, AffinityLine::Bond));
  REQUIRE(after.bond_tier_signed() == -1);
  REQUIRE(std::abs(after.bond_score() - tier_drop_target(AffinityLine::Bond, 0.05)) < 1e-9);

  const Affinity at_floor = line_affinity(BOND_FLOOR, BOND_FLOOR, 0.0, 0.0);
  Affinity same = at_floor;
  REQUIRE(!same.cap_line_shift(at_floor, AffinityLine::Bond));
  REQUIRE(same.bond_score() == BOND_FLOOR);
}

// ---- Wire strings, rejection and JSON shapes ----

TEST_CASE("affinity::AffinityLine wire string table round-trips") {
  const auto table = std::to_array<Wire<AffinityLine>>({
      {AffinityLine::Bond, "bond"},
      {AffinityLine::Chemistry, "chemistry"},
  });
  for (const auto& [line, wire] : table) {
    REQUIRE(Json(line).get<std::string>() == wire);
    REQUIRE(from_value<AffinityLine>(Json(std::string{wire})) == line);
    REQUIRE(as_str(line) == wire);
  }
}

TEST_CASE("affinity::AffinityLine rejects an unknown wire string") {
  REQUIRE_THROWS_AS(from_value<AffinityLine>(Json(std::string{"no_such_variant"})),
                    Json::exception);
  REQUIRE_THROWS_AS(from_value<AffinityLine>(Json(1)), Json::exception);
}

TEST_CASE("affinity::BondLabel wire string table round-trips") {
  const auto table = std::to_array<Wire<BondLabel>>({
      {BondLabel::Hatred, "hatred"},
      {BondLabel::Dislike, "dislike"},
      {BondLabel::Acquaintance, "acquaintance"},
      {BondLabel::Friend, "friend"},
      {BondLabel::CloseFriend, "close_friend"},
      {BondLabel::Confidant, "confidant"},
      {BondLabel::Soulmate, "soulmate"},
  });
  for (const auto& [label, wire] : table) {
    REQUIRE(Json(label).get<std::string>() == wire);
    REQUIRE(from_value<BondLabel>(Json(std::string{wire})) == label);
    REQUIRE(as_key(label) == wire);
  }
}

TEST_CASE("affinity::BondLabel rejects an unknown wire string") {
  REQUIRE_THROWS_AS(from_value<BondLabel>(Json(std::string{"no_such_variant"})), Json::exception);
  REQUIRE_THROWS_AS(from_value<BondLabel>(Json(1)), Json::exception);
}

TEST_CASE("affinity::ChemistryLabel wire string table round-trips") {
  const auto table = std::to_array<Wire<ChemistryLabel>>({
      {ChemistryLabel::Resentment, "resentment"},
      {ChemistryLabel::Spark, "spark"},
      {ChemistryLabel::Flirtation, "flirtation"},
      {ChemistryLabel::Crush, "crush"},
      {ChemistryLabel::Lover, "lover"},
      {ChemistryLabel::Beloved, "beloved"},
  });
  for (const auto& [label, wire] : table) {
    REQUIRE(Json(label).get<std::string>() == wire);
    REQUIRE(from_value<ChemistryLabel>(Json(std::string{wire})) == label);
    REQUIRE(as_key(label) == wire);
  }
}

TEST_CASE("affinity::ChemistryLabel rejects an unknown wire string") {
  REQUIRE_THROWS_AS(from_value<ChemistryLabel>(Json(std::string{"no_such_variant"})),
                    Json::exception);
  REQUIRE_THROWS_AS(from_value<ChemistryLabel>(Json(1)), Json::exception);
}

TEST_CASE("affinity::Affinity rejects a missing required field") {
  const Json valid = Json(fresh());
  REQUIRE_NOTHROW(from_value<Affinity>(valid));
  // Every field but the options and `relationship` is required.
  for (const char* key : {
           "id",
           "session_id",
           "user_id",
           "instance_id",
           "warmth",
           "trust",
           "intrigue",
           "intimacy",
           "patience",
           "tension",
           "warmth_grade",
           "patience_grade",
           "ghost_streak",
           "total_ghosts",
           "created_at",
           "updated_at",
       }) {
    Json broken = valid;
    broken.erase(key);
    REQUIRE_THROWS_AS(from_value<Affinity>(broken), Json::exception);
  }
  for (const char* key : {"last_ghost_at", "feeling_clause", "feeling_clause_at", "relationship"}) {
    Json trimmed = valid;
    trimmed.erase(key);
    REQUIRE_NOTHROW(from_value<Affinity>(trimmed));
  }
  REQUIRE_THROWS_AS(from_value<Affinity>(parse("[]")), Json::exception);
}

TEST_CASE("affinity::an Affinity writes its fields in declaration order and nulls its options") {
  const Json j = Json(fresh());
  std::vector<std::string> keys;
  for (const auto& item : j.items()) {
    keys.push_back(item.key());
  }
  const std::vector<std::string> want{
      "id",
      "session_id",
      "user_id",
      "instance_id",
      "warmth",
      "trust",
      "intrigue",
      "intimacy",
      "patience",
      "tension",
      "warmth_grade",
      "patience_grade",
      "ghost_streak",
      "last_ghost_at",
      "total_ghosts",
      "feeling_clause",
      "feeling_clause_at",
      "relationship",
      "created_at",
      "updated_at",
  };
  REQUIRE(keys == want);
  REQUIRE(j["last_ghost_at"].is_null());
  REQUIRE(j["feeling_clause"].is_null());
  REQUIRE(j["feeling_clause_at"].is_null());
  REQUIRE(sorted_dump(j["relationship"]) == R"({"cold_war_since":null,"status":"none"})");
}

TEST_CASE("affinity::an Affinity round-trips through JSON with every option set") {
  const auto at = [](std::uint32_t month, std::uint32_t day, std::uint32_t hour) {
    const auto value = Timestamp::with_ymd_and_hms(2026, month, day, hour, 0, 0);
    if (!value) {
      throw std::logic_error("No such local time");
    }
    return *value;
  };
  Affinity a = fresh();
  a.last_ghost_at =
      at(12, 13, 6) + Duration::seconds((35 * 60) + 31) + Duration::microseconds(123456);
  a.feeling_clause = "she warms to him";
  a.feeling_clause_at = at(12, 12, 1);
  a.ghost_streak = 3;
  a.total_ghosts = 7;
  a.warmth_grade = 3;
  a.relationship = Relationship{
      .status = RelationshipStatus::Dating,
      .cold_war_since = at(12, 1, 9),
  };
  const Json j = Json(a);
  REQUIRE(j["last_ghost_at"].get<std::string>() == "2026-12-13T06:35:31.123456Z");
  REQUIRE(j["feeling_clause_at"].get<std::string>() == "2026-12-12T01:00:00Z");
  REQUIRE(sorted_dump(j["relationship"]) ==
          R"({"cold_war_since":"2026-12-01T09:00:00Z","status":"dating"})");
  REQUIRE(from_value<Affinity>(j) == a);
}

TEST_CASE("affinity::an Affinity reads whole numbers for its f64 axes and rejects other types") {
  Json j = Json(fresh());
  j["warmth"] = 1;
  j["trust"] = 0;
  const auto a = from_value<Affinity>(j);
  REQUIRE(a.warmth == 1.0);
  REQUIRE(a.trust == 0.0);
  Json wrong = Json(fresh());
  wrong["warmth"] = "1.0";
  REQUIRE_THROWS_AS(from_value<Affinity>(wrong), Json::exception);
  Json fractional = Json(fresh());
  fractional["warmth_grade"] = 2.5;
  REQUIRE_THROWS_AS(from_value<Affinity>(fractional), Json::exception);
  Json huge = Json(fresh());
  huge["warmth_grade"] = 40000;
  REQUIRE_THROWS_AS(from_value<Affinity>(huge), Json::exception);
  Json big = Json(fresh());
  big["ghost_streak"] = 3000000000;
  REQUIRE_THROWS_AS(from_value<Affinity>(big), Json::exception);
}

TEST_CASE("affinity::AffinityDeltas rejects a missing required field") {
  const Json valid = parse(
      R"({"warmth": 0.1, "trust": 0.2, "intrigue": 0.3, "intimacy": 0.4, "patience": 0.5, "tension": 0.6})");
  REQUIRE(from_value<AffinityDeltas>(valid) == AffinityDeltas{.warmth = 0.1,
                                                              .trust = 0.2,
                                                              .intrigue = 0.3,
                                                              .intimacy = 0.4,
                                                              .patience = 0.5,
                                                              .tension = 0.6});
  for (const char* key : {"warmth", "trust", "intrigue", "intimacy", "patience", "tension"}) {
    Json broken = valid;
    broken.erase(key);
    REQUIRE_THROWS_AS(from_value<AffinityDeltas>(broken), Json::exception);
  }
  REQUIRE(
      sorted_dump(Json(AffinityDeltas{.trust = 1.0})) ==
      R"({"intimacy":0.0,"intrigue":0.0,"patience":0.0,"tension":0.0,"trust":1.0,"warmth":0.0})");
}

TEST_CASE("affinity::LabelTransition rejects a missing required field") {
  const Json valid = parse(R"({"from": "friend", "to": "confidant"})");
  REQUIRE(from_value<LabelTransition>(valid) ==
          LabelTransition{.from = "friend", .to = "confidant"});
  for (const char* key : {"from", "to"}) {
    Json broken = valid;
    broken.erase(key);
    REQUIRE_THROWS_AS(from_value<LabelTransition>(broken), Json::exception);
  }
}

TEST_CASE(
    "affinity::TurnLabelChanges skips a line that did not move and reads null or absent as none") {
  REQUIRE(Json(TurnLabelChanges{}).dump() == "{}");
  const TurnLabelChanges bond_only{.bond = LabelTransition{.from = "friend", .to = "confidant"}};
  REQUIRE(Json(bond_only).dump() == R"({"bond":{"from":"friend","to":"confidant"}})");
  const TurnLabelChanges both{
      .bond = LabelTransition{.from = "a", .to = "b"},
      .chemistry = LabelTransition{.from = "c", .to = "d"},
  };
  REQUIRE(Json(both).dump() ==
          R"({"bond":{"from":"a","to":"b"},"chemistry":{"from":"c","to":"d"}})");
  REQUIRE(from_value<TurnLabelChanges>(parse("{}")) == TurnLabelChanges{});
  REQUIRE(from_value<TurnLabelChanges>(parse(R"({"bond": null, "chemistry": null})")) ==
          TurnLabelChanges{});
  REQUIRE(from_value<TurnLabelChanges>(Json(both)) == both);
  REQUIRE(TurnLabelChanges{}.is_empty());
  REQUIRE(!bond_only.is_empty());
  REQUIRE_THROWS_AS(from_value<TurnLabelChanges>(parse(R"({"bond": {"from": "a"}})")),
                    Json::exception);
}

TEST_CASE("affinity::AxisGrades rejects a missing required field and a grade outside i8") {
  const Json valid = parse(R"({"trust": 2, "intrigue": -1, "intimacy": 3, "tension": -2})");
  REQUIRE(from_value<AxisGrades>(valid) == mixed_grades());
  for (const char* key : {"trust", "intrigue", "intimacy", "tension"}) {
    Json broken = valid;
    broken.erase(key);
    REQUIRE_THROWS_AS(from_value<AxisGrades>(broken), Json::exception);
  }
  // The judge's grades are clamped by `grade_turn`, but a stored one outside i8 is not read.
  Json high = valid;
  high["trust"] = 128;
  REQUIRE_THROWS_AS(from_value<AxisGrades>(high), Json::exception);
  Json low = valid;
  low["trust"] = -129;
  REQUIRE_THROWS_AS(from_value<AxisGrades>(low), Json::exception);
  Json edge = valid;
  edge["trust"] = 127;
  edge["intrigue"] = -128;
  REQUIRE(from_value<AxisGrades>(edge).trust == 127);
  REQUIRE(from_value<AxisGrades>(edge).intrigue == -128);
  Json fractional = valid;
  fractional["trust"] = 2.0;
  REQUIRE_THROWS_AS(from_value<AxisGrades>(fractional), Json::exception);
  REQUIRE(Json(mixed_grades()).dump() == R"({"trust":2,"intrigue":-1,"intimacy":3,"tension":-2})");
}

TEST_CASE("affinity::CrossPenaltyAssessed rejects a missing required field") {
  const Json valid = parse(R"({"trust": 0.1, "intrigue": 0.0, "intimacy": 0.2, "tension": 0.0})");
  REQUIRE(from_value<CrossPenaltyAssessed>(valid) ==
          CrossPenaltyAssessed{.trust = 0.1, .intrigue = 0.0, .intimacy = 0.2, .tension = 0.0});
  for (const char* key : {"trust", "intrigue", "intimacy", "tension"}) {
    Json broken = valid;
    broken.erase(key);
    REQUIRE_THROWS_AS(from_value<CrossPenaltyAssessed>(broken), Json::exception);
  }
  REQUIRE(!from_value<CrossPenaltyAssessed>(valid).is_zero());
  REQUIRE(CrossPenaltyAssessed{}.is_zero());
}

TEST_CASE("affinity::PendingDeltas reads an absent key as zero and ignores a stale warmth key") {
  REQUIRE(from_value<PendingDeltas>(parse("{}")) == PendingDeltas{});
  const auto p =
      from_value<PendingDeltas>(parse(R"({"warmth": 0.4, "trust": 0.1, "tension": -0.2})"));
  REQUIRE(p == PendingDeltas{.trust = 0.1, .intrigue = 0.0, .intimacy = 0.0, .tension = -0.2});
  REQUIRE(Json(p).dump() == R"({"trust":0.1,"intrigue":0.0,"intimacy":0.0,"tension":-0.2})");
  REQUIRE_THROWS_AS(from_value<PendingDeltas>(parse(R"({"trust": null})")), Json::exception);
  REQUIRE(PendingDeltas{}.is_zero());
  REQUIRE(!p.is_zero());
}

TEST_CASE("affinity::tier_floor is the lowest score of each tier and clamps its argument") {
  REQUIRE(tier_floor(1) == 0.0);
  REQUIRE(tier_floor(2) == 0.15);
  REQUIRE(tier_floor(3) == 0.35);
  REQUIRE(tier_floor(4) == 0.62);
  REQUIRE(tier_floor(5) == 0.9);
  REQUIRE(tier_floor(0) == 0.0);
  REQUIRE(tier_floor(9) == 0.9);
  for (std::uint8_t tier = 1; tier <= 5; ++tier) {
    REQUIRE(tier_index(tier_floor(tier)) == tier);
  }
}

TEST_CASE("affinity::AffinityLine knows its floor and its bottom tier") {
  REQUIRE(floor(AffinityLine::Bond) == BOND_FLOOR);
  REQUIRE(floor(AffinityLine::Chemistry) == CHEM_FLOOR);
  REQUIRE(BOND_FLOOR == -0.62);
  REQUIRE(CHEM_FLOOR == -0.35);
  REQUIRE(bottom_tier(AffinityLine::Bond) == -3);
  REQUIRE(bottom_tier(AffinityLine::Chemistry) == -2);
  REQUIRE(signed_tier(BOND_FLOOR) == bottom_tier(AffinityLine::Bond));
  REQUIRE(signed_tier(CHEM_FLOOR) == bottom_tier(AffinityLine::Chemistry));
}

TEST_CASE("affinity::an unrecorded affinity takes the column defaults of a fresh row") {
  const Affinity a = Affinity::unrecorded();
  const double endpoint = endpoint_value(2, 0.0, 1.0, AffinityTuning{}.floor_ratio);
  REQUIRE(a.id == Uuid::nil());
  REQUIRE(a.session_id == Uuid::nil());
  REQUIRE(a.user_id == Uuid::nil());
  REQUIRE(a.instance_id == Uuid::nil());
  REQUIRE(a.warmth == endpoint);
  REQUIRE(a.patience == endpoint);
  REQUIRE(a.trust == 0.0);
  REQUIRE(a.intrigue == 0.0);
  REQUIRE(a.intimacy == 0.0);
  REQUIRE(a.tension == 0.0);
  REQUIRE(a.warmth_grade == 2);
  REQUIRE(a.patience_grade == 2);
  REQUIRE(a.ghost_streak == 0);
  REQUIRE(a.total_ghosts == 0);
  REQUIRE(a.last_ghost_at == std::nullopt);
  REQUIRE(a.feeling_clause == std::nullopt);
  REQUIRE(a.feeling_clause_at == std::nullopt);
  REQUIRE(a.created_at == a.updated_at);
}

TEST_CASE("affinity::AffinityTuning starts at the 4.0 defaults") {
  const AffinityTuning t{};
  REQUIRE(t.grade_unit_bond == 0.0786);
  REQUIRE(t.grade_unit_chem == 0.0266);
  REQUIRE(t.neg_factor == 1.5);
  const std::array<double, 5> decay{1.0, 0.70, 0.45, 0.25, 0.10};
  REQUIRE(t.tier_decay == decay);
  REQUIRE(t.cross_penalty_ratio == 5.0 / 6.0);
  REQUIRE(t.cross_penalty_start == 0.35);
  REQUIRE(t.delta_threshold == 0.0);
  REQUIRE(t.demo_boost == 1.4);
  REQUIRE(t.floor_ratio == 0.2);
  REQUIRE(t.time_decay_rate == 0.02);
  REQUIRE(t.time_decay_floor == 0.5);
  REQUIRE(t.activity_turn_share == 0.25);
  REQUIRE(t.activity_turn_cap_short == 12);
  REQUIRE(t.activity_turn_cap_mid == 32);
  REQUIRE(t == AffinityTuning{});
  REQUIRE(t != AffinityTuning{.neg_factor = 2.0});
  REQUIRE(ENDPOINT_BOOST_MAX == 1.5);
  REQUIRE(EndpointLevelReads{} ==
          EndpointLevelReads{.warmth = std::nullopt, .patience = std::nullopt});
}

TEST_CASE("affinity::time decay does nothing for an update in the future") {
  Affinity a = fresh();
  a.updated_at = utc_now() + Duration::days(2);
  const Affinity before = a;
  a.apply_time_decay();
  REQUIRE(a == before);
}

TEST_CASE("affinity::refresh_endpoints applies the absence decay and the counterpart line") {
  const AffinityTuning t{};
  Affinity a = fresh();
  a.trust = 0.4;
  a.intrigue = 0.6;
  a.intimacy = 0.3;
  a.tension = 0.2;
  a.warmth_grade = 3;
  a.patience_grade = 1;
  a.updated_at = utc_now() - Duration::days(7);
  a.refresh_endpoints(t);
  const double decay = endpoint_time_decay(7.0, t.time_decay_rate, t.time_decay_floor);
  REQUIRE(std::abs(a.warmth - endpoint_value(3, a.chemistry_score(), decay, t.floor_ratio)) <
          1e-12);
  REQUIRE(std::abs(a.patience - endpoint_value(1, a.bond_score(), decay, t.floor_ratio)) < 1e-12);
  // The line axes are not this call's business.
  REQUIRE(a.trust == 0.4);
  REQUIRE(a.tension == 0.2);
}

TEST_CASE("affinity::apply_deltas stamps the update time") {
  const Timestamp start = utc_now();
  Affinity a = fresh();
  a.updated_at = start - Duration::days(1);
  a.apply_deltas(AffinityDeltas{});
  REQUIRE(a.updated_at >= start);
}

TEST_CASE("affinity::diff_labels reports a chemistry-only change") {
  Affinity before = zeroed();
  Affinity after = before;
  after.intimacy = 0.8;
  after.tension = 0.6; // chem = 0.7 -> tier 4 (lover)
  const TurnLabelChanges d = unwrap(diff_labels(before, after));
  REQUIRE(d.bond == std::nullopt);
  const LabelTransition chemistry = unwrap(d.chemistry);
  REQUIRE(chemistry.from == "spark");
  REQUIRE(chemistry.to == "lover");
}

TEST_CASE("affinity::the gate commits a balance that exactly meets the threshold") {
  const Affinity a = zeroed();
  const AffinityTuning t{.delta_threshold = 0.5};
  const GradeTurnOutcome met =
      turn(a, AxisGrades(), AffinityDeltas{.trust = 0.5}, PendingDeltas(), 1.0, t);
  REQUIRE(met.committed.trust == 0.5);
  REQUIRE(met.pending.trust == 0.0);
  const GradeTurnOutcome short_of =
      turn(a, AxisGrades(), AffinityDeltas{.trust = 0.25}, PendingDeltas(), 1.0, t);
  REQUIRE(short_of.committed.trust == 0.0);
  REQUIRE(short_of.pending.trust == 0.25);
  const GradeTurnOutcome negative =
      turn(a, AxisGrades(), AffinityDeltas{.trust = -0.5}, PendingDeltas(), 1.0, t);
  REQUIRE(negative.committed.trust == -0.5);
  REQUIRE(negative.pending.trust == 0.0);
}

// A fused multiply-add rounds once where upstream rounds twice: Rust never contracts a multiply and
// an add. The expected values are the results of the upstream functions; for each input a fused
// multiply-add changes the last bit.
TEST_CASE("affinity::endpoint_boost matches upstream bit for bit where a fused multiply-add would "
          "differ") {
  REQUIRE(endpoint_boost(2e-5) == 0x1.762966aefe64ap-1);
  REQUIRE(endpoint_boost(5e-5) == 0x1.762c6d0440e7ep-1);
  REQUIRE(endpoint_boost(0.00012) == 0x1.76337bcb316f8p-1);
}

TEST_CASE("affinity::endpoint_time_decay matches upstream bit for bit where a fused multiply-add "
          "would differ") {
  REQUIRE(endpoint_time_decay(0.247, 0.02, 0.5) == 0x1.fd78811b1d92cp-1);
  REQUIRE(endpoint_time_decay(0.469, 0.02, 0.5) == 0x1.fb328b6d86ec2p-1);
}

TEST_CASE("affinity::the tier targets match upstream bit for bit where a fused multiply-add would "
          "differ") {
  REQUIRE(tier_drop_target(AffinityLine::Chemistry, 0.0087) == -0x1.2161e4f765fd8p-3);
  REQUIRE(tier_drop_target(AffinityLine::Chemistry, 0.3555) == 0x1.3b8b302a7a1f2p-3);
  REQUIRE(tier_raise_target(0.0069) == 0x1.460aa64c2f838p-3);
  REQUIRE(tier_raise_target(0.0124) == 0x1.550f6da2e25f4p-3);
}

TEST_CASE(
    "affinity::the line moves match upstream bit for bit where a fused multiply-add would differ") {
  // cap_line_shift pulls both axes back by one ratio of their own deltas.
  const Affinity before = line_affinity(0.2, 0.2, 0.3, 0.1);
  Affinity capped = before;
  capped.trust = 1.0;
  capped.intrigue = 0.3;
  REQUIRE(capped.cap_line_shift(before, AffinityLine::Bond));
  REQUIRE(capped.trust == 0x1.2c5f92c5f92c6p-1);
  REQUIRE(capped.intrigue == 0x1.fc962fc962fc9p-3);

  const Affinity before_chem = line_affinity(0.0, 0.0, 0.92, 0.92);
  Affinity capped_chem = before_chem;
  capped_chem.intimacy = 0.002;
  capped_chem.tension = 0.0035;
  REQUIRE(capped_chem.cap_line_shift(before_chem, AffinityLine::Chemistry));
  REQUIRE(capped_chem.intimacy == 0x1.5a02859b7804ap-1);
  REQUIRE(capped_chem.tension == 0x1.5a36d274ea493p-1);

  // drop_line_tier lands the line one tier down, from the tier-4 line and from the tier-2 line.
  const double bond_score = -0.3392;
  const Affinity before_bond =
      line_affinity(bond_score, bond_score * 0.9, bond_score * 0.7, bond_score * 0.6);
  Affinity dropped = before_bond;
  dropped.drop_line_tier(before_bond, AffinityLine::Bond);
  REQUIRE(dropped.trust == -0x1.32ef911cf355ep-1);
  REQUIRE(dropped.intrigue == -0x1.21919ac79702fp-1);

  const double chem_score = -0.11439999999999995;
  const Affinity before_line =
      line_affinity(chem_score, chem_score * 0.9, chem_score * 0.7, chem_score * 0.6);
  Affinity dropped_chem = before_line;
  dropped_chem.drop_line_tier(before_line, AffinityLine::Chemistry);
  REQUIRE(dropped_chem.intimacy == -0x1.04fbc478b20a0p-2);
  REQUIRE(dropped_chem.tension == -0x1.f289ae227604cp-3);
}

TEST_CASE("affinity::the structs read serde's positional array") {
  REQUIRE(round_trip<AffinityDeltas>("[0.5,0.25,0,-0.125,1,0.1]") ==
          R"({"warmth":0.5,"trust":0.25,"intrigue":0.0,"intimacy":-0.125,"patience":1.0,)"
          R"("tension":0.1})");
  REQUIRE(round_trip<CrossPenaltyAssessed>("[0.5,1,-2,0.25]") ==
          R"({"trust":0.5,"intrigue":1.0,"intimacy":-2.0,"tension":0.25})");
  REQUIRE(round_trip<AxisGrades>("[1,-4,0,127]") ==
          R"({"trust":1,"intrigue":-4,"intimacy":0,"tension":127})");
  REQUIRE(round_trip<LabelTransition>(R"(["a","b"])") == R"({"from":"a","to":"b"})");
  const auto rejected_deltas = std::to_array<std::string_view>({
      "[1,2,3,4,5]",
      "[1,2,3,4,5,6,7]",
      "[1,2,3,4,5,true]",
  });
  for (const std::string_view text : rejected_deltas) {
    REQUIRE_THROWS_AS(from_value<AffinityDeltas>(parse(text)), Json::exception);
  }
  REQUIRE_THROWS_AS(from_value<CrossPenaltyAssessed>(parse("[0.5,1,-2]")), Json::exception);
  REQUIRE_THROWS_AS(from_value<AxisGrades>(parse("[1,-4,0,128]")), Json::exception);
  REQUIRE_THROWS_AS(from_value<AxisGrades>(parse("[1,-4,0.0,1]")), Json::exception);
  REQUIRE_THROWS_AS(from_value<LabelTransition>(parse(R"(["a"])")), Json::exception);
}

TEST_CASE("affinity::PendingDeltas and TurnLabelChanges may stop short, as their fields default") {
  REQUIRE(round_trip<PendingDeltas>("[]") ==
          R"({"trust":0.0,"intrigue":0.0,"intimacy":0.0,"tension":0.0})");
  REQUIRE(round_trip<PendingDeltas>("[0.5]") ==
          R"({"trust":0.5,"intrigue":0.0,"intimacy":0.0,"tension":0.0})");
  REQUIRE(round_trip<PendingDeltas>("[0.5,1,-2,0.25]") ==
          R"({"trust":0.5,"intrigue":1.0,"intimacy":-2.0,"tension":0.25})");
  REQUIRE_THROWS_AS(from_value<PendingDeltas>(parse("[0.5,1,-2,0.25,0]")), Json::exception);
  REQUIRE_THROWS_AS(from_value<PendingDeltas>(parse("[null]")), Json::exception);
  REQUIRE(round_trip<TurnLabelChanges>("[]") == "{}");
  REQUIRE(round_trip<TurnLabelChanges>(R"([["a","b"]])") == R"({"bond":{"from":"a","to":"b"}})");
  REQUIRE(round_trip<TurnLabelChanges>(R"([null,["c","d"]])") ==
          R"({"chemistry":{"from":"c","to":"d"}})");
  REQUIRE_THROWS_AS(from_value<TurnLabelChanges>(parse(R"([["a","b"],["c","d"],null])")),
                    Json::exception);
  REQUIRE_THROWS_AS(from_value<TurnLabelChanges>(parse(R"([["a"]])")), Json::exception);
}

TEST_CASE("affinity::an Affinity array cannot skip its defaulted relationship") {
  constexpr std::string_view head =
      R"(["6f9619ff-8b86-d011-b42d-00c04fc964ff","6f9619ff-8b86-d011-b42d-00c04fc964ff",)"
      R"("6f9619ff-8b86-d011-b42d-00c04fc964ff","6f9619ff-8b86-d011-b42d-00c04fc964ff",)"
      R"(0.5,0.5,0.5,0.5,0.5,0.5,2,2,0,null,0,null,null)";
  constexpr std::string_view stamps = R"("2026-12-13T08:00:00Z","2026-12-13T08:00:00Z")";
  constexpr std::string_view line =
      R"({"id":"6f9619ff-8b86-d011-b42d-00c04fc964ff",)"
      R"("session_id":"6f9619ff-8b86-d011-b42d-00c04fc964ff",)"
      R"("user_id":"6f9619ff-8b86-d011-b42d-00c04fc964ff",)"
      R"("instance_id":"6f9619ff-8b86-d011-b42d-00c04fc964ff",)"
      R"("warmth":0.5,"trust":0.5,"intrigue":0.5,"intimacy":0.5,"patience":0.5,"tension":0.5,)"
      R"("warmth_grade":2,"patience_grade":2,"ghost_streak":0,"last_ghost_at":null,)"
      R"("total_ghosts":0,"feeling_clause":null,"feeling_clause_at":null,"relationship":)";
  constexpr std::string_view tail = R"(,"created_at":"2026-12-13T08:00:00Z",)"
                                    R"("updated_at":"2026-12-13T08:00:00Z"})";
  REQUIRE(round_trip<Affinity>(cat({head, R"(,["fwb",null],)", stamps, "]"})) ==
          cat({line, R"({"status":"fwb","cold_war_since":null})", tail}));
  REQUIRE(round_trip<Affinity>(cat({head, R"(,{"status":"none"},)", stamps, "]"})) ==
          cat({line, R"({"status":"none","cold_war_since":null})", tail}));
  // Stopping before `created_at` leaves a required field out, whether or not `relationship` is in.
  REQUIRE_THROWS_AS(from_value<Affinity>(parse(cat({head, "]"}))), Json::exception);
  REQUIRE_THROWS_AS(from_value<Affinity>(parse(cat({head, R"(,{"status":"none"}])"}))),
                    Json::exception);
  // Nothing follows `updated_at`.
  REQUIRE_THROWS_AS(from_value<Affinity>(parse(cat({head, R"(,["fwb",null],)", stamps, ",null]"}))),
                    Json::exception);
  // The optional fields without `default` are positions too: a number is not a timestamp.
  REQUIRE_THROWS_AS(
      from_value<Affinity>(
          parse(R"(["6f9619ff-8b86-d011-b42d-00c04fc964ff","6f9619ff-8b86-d011-b42d-00c04fc964ff",)"
                R"("6f9619ff-8b86-d011-b42d-00c04fc964ff","6f9619ff-8b86-d011-b42d-00c04fc964ff",)"
                R"(0.5,0.5,0.5,0.5,0.5,0.5,2,2,0,0,null,null,null,{"status":"none"},)"
                R"("2026-12-13T08:00:00Z","2026-12-13T08:00:00Z"])")),
      Json::exception);
}
