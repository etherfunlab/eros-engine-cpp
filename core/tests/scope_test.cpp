// SPDX-License-Identifier: MIT
#include "eros/core/affinity.hpp"
#include "eros/core/affinity_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

using namespace eros::core;

namespace {

// `Option::unwrap`.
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

template <class T> Json to_value(const T& value) { return Json(value); }

template <class T> T from_value(const Json& value) { return value.get<T>(); }

// The bytes serde_json prints for `text` read as a `T`.
template <class T> std::string round_trip(std::string_view text) {
  return Json(from_value<T>(parse(text))).dump();
}

Affinity affinity(double warmth, double trust, double intrigue, double intimacy, double patience,
                  double tension) {
  const Timestamp now = utc_now();
  return Affinity{
      .id = uuid_of("00000000-0000-4000-8000-000000000001"),
      .session_id = uuid_of("00000000-0000-4000-8000-000000000002"),
      .user_id = uuid_of("00000000-0000-4000-8000-000000000003"),
      .instance_id = uuid_of("00000000-0000-4000-8000-000000000004"),
      .warmth = warmth,
      .trust = trust,
      .intrigue = intrigue,
      .intimacy = intimacy,
      .patience = patience,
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

RecallGate gate(std::uint8_t bond_tier, std::uint8_t chem_tier) {
  return RecallGate{
      .bond_tier = bond_tier,
      .chem_tier = chem_tier,
  };
}

} // namespace

TEST_CASE("scope::intimate_field_thresholds_match_the_spec_table") {
  using enum AffinityLine;
  using enum IntimateField;
  const auto want = std::to_array<std::pair<IntimateField, std::pair<AffinityLine, std::uint8_t>>>({
      {LoveValues, {Chemistry, 2}},
      {RelationshipHistory, {Chemistry, 3}},
      {Kinks, {Chemistry, 4}},
      {Interests, {Bond, 2}},
      {EmotionalNeeds, {Bond, 3}},
      {Family, {Bond, 3}},
      {FinanceStatus, {Bond, 4}},
      {MentalHealth, {Bond, 4}},
  });
  for (const auto& [f, t] : want) {
    REQUIRE(threshold(f) == t);
  }
  REQUIRE(IntimateField_ALL.size() == 8);
}

TEST_CASE("scope::a_field_unlocks_at_its_tier_on_its_own_line_only") {
  for (const IntimateField f : IntimateField_ALL) {
    const auto [line, min] = threshold(f);
    // The other line is maxed: it must not unlock the field.
    const auto on = [line](std::uint8_t t) {
      switch (line) {
      case AffinityLine::Bond:
        return gate(t, 5);
      case AffinityLine::Chemistry:
        return gate(5, t);
      }
      throw std::logic_error("enumerator out of range");
    };
    REQUIRE(!on(static_cast<std::uint8_t>(min - 1)).allows(f));
    REQUIRE(on(min).allows(f));
  }
  REQUIRE(!gate(5, 3).allows(IntimateField::Kinks));
  REQUIRE(!gate(3, 5).allows(IntimateField::FinanceStatus));
}

TEST_CASE("scope::memory_domains_mirror_their_fields") {
  using enum IntimateField;
  const auto mirrored = std::to_array<std::pair<std::string_view, IntimateField>>({
      {"sexuality", Kinks},
      {"kink", Kinks},
      {"romance", LoveValues},
      {"family", Family},
      {"finance", FinanceStatus},
      {"health", MentalHealth},
      {"mental_health", MentalHealth},
      {"Sexuality", Kinks},
      {" sexuality ", Kinks},
  });
  for (const auto& [d, f] : mirrored) {
    REQUIRE(IntimateField_from_memory_domain(d) == std::optional<IntimateField>{f});
  }
  for (const std::string_view d :
       std::to_array<std::string_view>({"career", "communication", "", "sexual"})) {
    REQUIRE(IntimateField_from_memory_domain(d) == std::nullopt);
  }
}

TEST_CASE("scope::memory_domain_gate") {
  REQUIRE(RecallGate::STRANGER.allows_memory_domain(std::nullopt));
  REQUIRE(RecallGate::STRANGER.allows_memory_domain(std::string_view{"career"}));
  REQUIRE(!gate(1, 3).allows_memory_domain(std::string_view{"sexuality"}));
  REQUIRE(gate(1, 4).allows_memory_domain(std::string_view{"sexuality"}));
  REQUIRE(gate(1, 2).allows_memory_domain(std::string_view{"romance"}));
  REQUIRE(!gate(5, 1).allows_memory_domain(std::string_view{"romance"}));
}

TEST_CASE("scope::profile_k_ramps_on_the_higher_tier") {
  REQUIRE(!RecallGate::STRANGER.recalls_profile_layer());
  REQUIRE(gate(1, 2).recalls_profile_layer());
  for (const std::int32_t k : {1, 2, 4}) {
    REQUIRE(RecallGate::STRANGER.profile_k(k) == 0);
  }
  REQUIRE(gate(2, 1).profile_k(2) == 1);
  REQUIRE(gate(1, 2).profile_k(4) == 2);
  REQUIRE(gate(2, 1).profile_k(1) == 1); // ⌈1/2⌉
  REQUIRE(gate(1, 3).profile_k(4) == 4);
  REQUIRE(gate(5, 5).profile_k(2) == 2);
}

TEST_CASE("scope::relationship_k_is_capped_by_the_higher_tier") {
  std::vector<std::int32_t> got;
  for (const RecallGate g : {gate(1, 1), gate(2, 1), gate(1, 3), gate(5, 5)}) {
    got.push_back(g.relationship_k(3));
  }
  REQUIRE(got == std::vector<std::int32_t>{1, 2, 3, 3});
  REQUIRE(gate(1, 1).relationship_k(2) == 1);
  REQUIRE(gate(5, 1).relationship_k(2) == 2);
}

TEST_CASE("scope::gate_reads_the_two_line_tiers") {
  REQUIRE(RecallGate::from_affinity(Affinity::unrecorded()) == RecallGate::STRANGER);
  // bond = (trust + intrigue)/2 = 0.7 → tier 4;
  // chemistry = (intimacy + tension)/2 = 0.4 → tier 3.
  const Affinity a = affinity(0.5, 0.7, 0.7, 0.4, 0.5, 0.4);
  REQUIRE(RecallGate::from_affinity(a) == gate(4, 3));
}

TEST_CASE("scope::memory_scope_resolution_table") {
  using enum InsightMode;
  using Resolved = std::tuple<InsightMode, bool, bool>;
  REQUIRE(resolve(MemoryScope::Full) == Resolved{Full, true, true});
  REQUIRE(resolve(MemoryScope::NeutralAndRelationship) == Resolved{Neutral, true, true});
  REQUIRE(resolve(MemoryScope::RelationshipOnly) == Resolved{Off, false, true});
  REQUIRE(resolve(MemoryScope::NeutralOnly) == Resolved{Neutral, false, false});
  REQUIRE(resolve(MemoryScope::InsightsOnly) == Resolved{Full, false, false});
  REQUIRE(resolve(MemoryScope::None) == Resolved{Off, false, false});
}

TEST_CASE("scope::memory_scope_default_is_neutral_and_relationship") {
  REQUIRE(MemoryScope_default() == MemoryScope::NeutralAndRelationship);
}

TEST_CASE("scope::memory_scope_serde_snake_case") {
  const auto s = from_value<MemoryScope>(parse("\"relationship_only\""));
  REQUIRE(s == MemoryScope::RelationshipOnly);
  // multi-word default variant round-trips
  const auto n = from_value<MemoryScope>(parse("\"neutral_and_relationship\""));
  REQUIRE(n == MemoryScope::NeutralAndRelationship);
  REQUIRE(to_value(MemoryScope::NeutralAndRelationship).dump() == "\"neutral_and_relationship\"");
  REQUIRE_THROWS_AS(from_value<MemoryScope>(parse("\"bogus\"")), Json::exception);
}

TEST_CASE("scope::affinity_scope_contains_matches_fields") {
  const AffinityScope s = AffinityScope::bond();
  REQUIRE(s.contains(AffinityAxis::Warmth));
  REQUIRE(s.contains(AffinityAxis::Intimacy));
  REQUIRE(s.contains(AffinityAxis::Tension));
  REQUIRE(!s.contains(AffinityAxis::Trust));
  REQUIRE(!s.contains(AffinityAxis::Intrigue));
  REQUIRE(!s.contains(AffinityAxis::Patience));
}

TEST_CASE("scope::affinity_scope_default_is_bond") {
  const AffinityScope d{};
  REQUIRE(d == AffinityScope::bond());
  REQUIRE((d.warmth && d.intimacy && d.tension));
  REQUIRE((!d.trust && !d.intrigue && !d.patience));
}

TEST_CASE("scope::affinity_scope_chemistry_and_full") {
  const AffinityScope c = AffinityScope::chemistry();
  REQUIRE((c.trust && c.intrigue && c.patience));
  REQUIRE((!c.warmth && !c.intimacy && !c.tension));
  const AffinityScope f = AffinityScope::full();
  REQUIRE(!f.is_empty());
  REQUIRE((f.warmth && f.trust && f.intrigue && f.intimacy && f.patience && f.tension));
}

TEST_CASE("scope::affinity_scope_from_axes_and_empty") {
  const AffinityScope s =
      AffinityScope::from_axes(std::array{AffinityAxis::Warmth, AffinityAxis::Trust});
  REQUIRE((s.warmth && s.trust));
  REQUIRE((!s.intrigue && !s.intimacy && !s.patience && !s.tension));
  REQUIRE(AffinityScope::from_axes(std::span<const AffinityAxis>{}).is_empty());
  REQUIRE(AffinityScope::none().is_empty());
}

TEST_CASE("scope::affinity_scope_active_count") {
  REQUIRE(AffinityScope::none().active_count() == 0);
  REQUIRE(AffinityScope::bond().active_count() == 3);
  REQUIRE(AffinityScope::full().active_count() == 6);
  const AffinityScope one = AffinityScope::from_axes(std::array{AffinityAxis::Warmth});
  REQUIRE(one.active_count() == 1);
}

TEST_CASE("scope::affinity_axis_serde_snake_case") {
  const auto a = from_value<AffinityAxis>(parse("\"warmth\""));
  REQUIRE(a == AffinityAxis::Warmth);
  REQUIRE_THROWS_AS(from_value<AffinityAxis>(parse("\"warm\"")), Json::exception);
}

TEST_CASE("scope::length_score_named_cases") {
  // warmth=0.5 (0..1 as of 4.0) → warm01=0.5; intimacy=0.5; tension=0.5 → bond=0.5
  // trust=0.9; intrigue=0.9; patience=0.9 → chemistry=0.9
  const Affinity a = affinity(0.5, 0.9, 0.9, 0.5, 0.9, 0.5);
  const double bond = unwrap(AffinityScope::bond().length_score(a));
  const double chem = unwrap(AffinityScope::chemistry().length_score(a));
  const double full = unwrap(AffinityScope::full().length_score(a));
  REQUIRE(std::abs(bond - 0.5) < 1e-9);
  REQUIRE(std::abs(chem - 0.9) < 1e-9);
  REQUIRE(std::abs(full - 0.7) < 1e-9); // (0.5 + 0.9) / 2
  REQUIRE(AffinityScope::none().length_score(a) == std::nullopt);
}

TEST_CASE("scope::length_score_array_activates_both_triads") {
  const Affinity a = affinity(0.5, 0.9, 0.9, 0.5, 0.9, 0.5);
  // warmth ∈ bond, trust ∈ chemistry → both active → avg
  const AffinityScope s =
      AffinityScope::from_axes(std::array{AffinityAxis::Warmth, AffinityAxis::Trust});
  REQUIRE(std::abs(unwrap(s.length_score(a)) - 0.7) < 1e-9);
}

TEST_CASE("scope::affinity_scope_half_detection") {
  REQUIRE(AffinityScope::bond().any_bond_axis());
  REQUIRE(!AffinityScope::bond().any_chemistry_axis());
  REQUIRE(AffinityScope::chemistry().any_chemistry_axis());
  REQUIRE(!AffinityScope::chemistry().any_bond_axis());
  REQUIRE(AffinityScope::full().any_bond_axis());
  REQUIRE(AffinityScope::full().any_chemistry_axis());
  REQUIRE(!AffinityScope::none().any_bond_axis());
  REQUIRE(!AffinityScope::none().any_chemistry_axis());
  // A single axis activates exactly its half.
  const AffinityScope w = AffinityScope::from_axes(std::array{AffinityAxis::Warmth});
  REQUIRE((w.any_bond_axis() && !w.any_chemistry_axis()));
  const AffinityScope t = AffinityScope::from_axes(std::array{AffinityAxis::Trust});
  REQUIRE((t.any_chemistry_axis() && !t.any_bond_axis()));
}

TEST_CASE("scope::romance_compatible_truth_table") {
  const auto cases = std::to_array<std::pair<AffinityScope, bool>>({
      {AffinityScope::chemistry(), true},
      {AffinityScope::full(), true},
      {AffinityScope::from_axes(std::array{AffinityAxis::Patience}), true},
      {AffinityScope::bond(), false},
      {AffinityScope(), false}, // engine defaults
      {AffinityScope::from_axes(std::array{AffinityAxis::Warmth}), false},
      {AffinityScope::none(), false},
  });
  for (const auto& [a, want] : cases) {
    REQUIRE(romance_compatible(a) == want);
  }
}

// Spec 2026-12-05-sauna-ladder-and-ask-wear-fkk-design.md §5: a pair that
// is not compatible reads as a compatible pair at tier 3 once its
// chemistry is in tier 5, and as itself below; a compatible pair always
// reads as itself.
TEST_CASE("scope::pair_read_lifts_an_incompatible_pair_at_tier_five") {
  const double tier5 = tier_floor(5);
  for (const double chemistry : {0.0, 0.2, 0.5, tier5 - 1e-9}) {
    const PairRead read = pair_read(AffinityScope::bond(), chemistry);
    REQUIRE(!read.compatible);
    REQUIRE(read.chemistry == chemistry);
  }
  for (const double chemistry : {tier5, 0.95, 1.0}) {
    const PairRead read = pair_read(AffinityScope::bond(), chemistry);
    REQUIRE(read.compatible);
    REQUIRE(read.tier() == 3);
    REQUIRE(read.chemistry == tier_floor(3));
  }
  for (const double chemistry : {0.0, 0.5, tier5, 0.97, 1.0}) {
    const PairRead read = pair_read(AffinityScope::full(), chemistry);
    REQUIRE(read.compatible);
    REQUIRE(read.chemistry == chemistry);
    REQUIRE(read.tier() == tier_index(chemistry));
  }
}

TEST_CASE("scope::MemoryScope wire string table round-trips") {
  const auto table = std::to_array<Wire<MemoryScope>>({
      {MemoryScope::Full, "full"},
      {MemoryScope::NeutralAndRelationship, "neutral_and_relationship"},
      {MemoryScope::RelationshipOnly, "relationship_only"},
      {MemoryScope::NeutralOnly, "neutral_only"},
      {MemoryScope::InsightsOnly, "insights_only"},
      {MemoryScope::None, "none"},
  });
  for (const auto& [value, wire] : table) {
    REQUIRE(to_value(value).get<std::string>() == wire);
    REQUIRE(from_value<MemoryScope>(Json(std::string{wire})) == value);
  }
}

TEST_CASE("scope::MemoryScope rejects an unknown wire string") {
  REQUIRE_THROWS_AS(from_value<MemoryScope>(Json("no_such_variant")), Json::exception);
  REQUIRE_THROWS_AS(from_value<MemoryScope>(Json("Full")), Json::exception);
  REQUIRE_THROWS_AS(from_value<MemoryScope>(Json(1)), Json::exception);
}

TEST_CASE("scope::AffinityAxis wire string table round-trips") {
  const auto table = std::to_array<Wire<AffinityAxis>>({
      {AffinityAxis::Warmth, "warmth"},
      {AffinityAxis::Trust, "trust"},
      {AffinityAxis::Intrigue, "intrigue"},
      {AffinityAxis::Intimacy, "intimacy"},
      {AffinityAxis::Patience, "patience"},
      {AffinityAxis::Tension, "tension"},
  });
  for (const auto& [value, wire] : table) {
    REQUIRE(to_value(value).get<std::string>() == wire);
    REQUIRE(from_value<AffinityAxis>(Json(std::string{wire})) == value);
  }
}

TEST_CASE("scope::AffinityAxis rejects an unknown wire string") {
  REQUIRE_THROWS_AS(from_value<AffinityAxis>(Json("no_such_variant")), Json::exception);
}

TEST_CASE("scope::AffinityScope rejects a missing required field") {
  const Json valid = parse(R"({"warmth": true, "trust": false, "intrigue": false,
                               "intimacy": true, "patience": false, "tension": true})");
  REQUIRE(from_value<AffinityScope>(valid) == AffinityScope::bond());
  Json without = valid;
  without.erase("warmth");
  REQUIRE_THROWS_AS(from_value<AffinityScope>(without), Json::exception);
  // Every field is required, not only the first.
  for (const char* key : {"trust", "intrigue", "intimacy", "patience", "tension"}) {
    Json dropped = valid;
    dropped.erase(key);
    REQUIRE_THROWS_AS(from_value<AffinityScope>(dropped), Json::exception);
  }
}

TEST_CASE("scope::AffinityScope writes its six fields in declaration order") {
  REQUIRE(to_value(AffinityScope::bond()).dump() ==
          R"({"warmth":true,"trust":false,"intrigue":false,"intimacy":true,"patience":false,)"
          R"("tension":true})");
  const AffinityScope odd = AffinityScope::from_axes(
      std::array{AffinityAxis::Trust, AffinityAxis::Patience, AffinityAxis::Warmth});
  REQUIRE(from_value<AffinityScope>(to_value(odd)) == odd);
}

TEST_CASE("scope::AffinityScope ignores unknown fields and rejects a mistyped one") {
  const Json extra = parse(R"({"warmth": true, "trust": true, "intrigue": true,
                               "intimacy": true, "patience": true, "tension": true, "x": 1})");
  REQUIRE(from_value<AffinityScope>(extra) == AffinityScope::full());
  const Json mistyped = parse(R"({"warmth": 1, "trust": true, "intrigue": true,
                                  "intimacy": true, "patience": true, "tension": true})");
  REQUIRE_THROWS_AS(from_value<AffinityScope>(mistyped), Json::exception);
  REQUIRE_THROWS_AS(from_value<AffinityScope>(parse("true")), Json::exception);
}

TEST_CASE("scope::a memory domain is trimmed as Unicode white space and folded in ASCII only") {
  // U+3000, U+00A0, U+2003 and U+0085 are White_Space.
  REQUIRE(IntimateField_from_memory_domain("\xE3\x80\x80sexuality\xC2\xA0") ==
          std::optional<IntimateField>{IntimateField::Kinks});
  REQUIRE(IntimateField_from_memory_domain("\xE2\x80\x83MENTAL_Health\xC2\x85") ==
          std::optional<IntimateField>{IntimateField::MentalHealth});
  REQUIRE(IntimateField_from_memory_domain(" \t\r\nFinance\n") ==
          std::optional<IntimateField>{IntimateField::FinanceStatus});
  // U+212A KELVIN SIGN lowercases to `k` in Unicode, not in ASCII; U+200B is not White_Space.
  REQUIRE(IntimateField_from_memory_domain("\xE2\x84\xAAink") == std::nullopt);
  REQUIRE(IntimateField_from_memory_domain("\xE2\x80\x8Bkink") == std::nullopt);
  // Inner spaces stay.
  REQUIRE(IntimateField_from_memory_domain("mental health") == std::nullopt);
  REQUIRE(IntimateField_from_memory_domain("   ") == std::nullopt);
}

TEST_CASE("scope::IntimateField_ALL lists the eight fields once, in declaration order") {
  for (std::size_t i = 0; i < IntimateField_ALL.size(); ++i) {
    REQUIRE(static_cast<std::size_t>(IntimateField_ALL.at(i)) == i);
  }
  REQUIRE(static_cast<std::size_t>(IntimateField::MentalHealth) == 7);
}

TEST_CASE("scope::profile_k wraps at the top of i32 as Rust's release build does") {
  constexpr auto kMax = std::numeric_limits<std::int32_t>::max();
  constexpr auto kMin = std::numeric_limits<std::int32_t>::min();
  // `(k + 1) / 2` with `k + 1` wrapped to `i32::MIN` at tier 2.
  REQUIRE(gate(2, 1).profile_k(kMax) == -1073741824);
  REQUIRE(gate(1, 2).profile_k(kMax) == -1073741824);
  REQUIRE(gate(2, 1).profile_k(kMax - 1) == 1073741823);
  REQUIRE(gate(2, 1).profile_k(kMin) == -1073741823);
  // Tiers that do not halve do not add.
  REQUIRE(gate(1, 1).profile_k(kMax) == 0);
  REQUIRE(gate(3, 1).profile_k(kMax) == kMax);
}

TEST_CASE("scope::the memory layers read tiers outside 1..=5 and integer division as Rust does") {
  // `0 | 1 => 0`, and a tier above the ladder reads as "all of it".
  REQUIRE(gate(0, 0).profile_k(4) == 0);
  REQUIRE(!gate(0, 0).recalls_profile_layer());
  REQUIRE(gate(0, 0).relationship_k(3) == 0);
  REQUIRE(gate(9, 1).profile_k(4) == 4);
  REQUIRE(gate(9, 1).relationship_k(3) == 3);
  // `(k + 1) / 2` truncates toward zero, also below zero.
  REQUIRE(gate(2, 1).profile_k(0) == 0);
  REQUIRE(gate(2, 1).profile_k(-2) == 0);
  REQUIRE(gate(2, 1).profile_k(-3) == -1);
  REQUIRE(gate(2, 1).relationship_k(-1) == -1);
}

TEST_CASE("scope::length_score reads warmth no lower than 0 and no higher than 1") {
  // warm01 = clamp(-0.4) = 0, clamp(1.7) = 1; the composites clamp too.
  const Affinity low = affinity(-0.4, 0.0, 0.0, 0.0, 0.0, 0.0);
  REQUIRE(unwrap(AffinityScope::bond().length_score(low)) == 0.0);
  const Affinity high = affinity(1.7, 1.0, 1.0, 1.0, 1.0, 1.0);
  REQUIRE(unwrap(AffinityScope::bond().length_score(high)) == 1.0);
  // The warmth term is clamped before the average, not only the average after it.
  const Affinity over = affinity(1.7, 0.0, 0.0, 0.0, 0.0, 0.0);
  REQUIRE(std::abs(unwrap(AffinityScope::bond().length_score(over)) - (1.0 / 3.0)) < 1e-12);
  const Affinity under = affinity(-0.4, 0.0, 0.0, 0.6, 0.0, 0.6);
  REQUIRE(std::abs(unwrap(AffinityScope::bond().length_score(under)) - 0.4) < 1e-12);
  const Affinity below = affinity(0.0, -0.5, -0.5, -0.3, -0.5, -0.3);
  REQUIRE(unwrap(AffinityScope::chemistry().length_score(below)) == 0.0);
  // Only the half that is in scope counts: tension alone selects the bond half.
  const Affinity mixed = affinity(0.3, 0.9, 0.9, 0.6, 0.9, 0.6);
  const AffinityScope tension = AffinityScope::from_axes(std::array{AffinityAxis::Tension});
  REQUIRE(unwrap(tension.length_score(mixed)) == unwrap(AffinityScope::bond().length_score(mixed)));
}

TEST_CASE("scope::length_score matches upstream bit for bit") {
  // Expected bits come from running upstream's `length_score`; they pin the order of the sums.
  const Affinity a = affinity(0.37, 0.61, 0.43, 0.29, 0.52, 0.18);
  REQUIRE(unwrap(AffinityScope::bond().length_score(a)) == 0x1.1eb851eb851ebp-2);
  REQUIRE(unwrap(AffinityScope::chemistry().length_score(a)) == 0x1.0a3d70a3d70a4p-1);
  REQUIRE(unwrap(AffinityScope::full().length_score(a)) == 0x1.999999999999ap-2);
  const Affinity b = affinity(1.7, 0.3, 0.2, 0.9, 0.1, 0.5);
  REQUIRE(unwrap(AffinityScope::bond().length_score(b)) == 0x1.9999999999999p-1);
  REQUIRE(unwrap(AffinityScope::chemistry().length_score(b)) == 0x1.9999999999999p-3);
  REQUIRE(unwrap(AffinityScope::full().length_score(b)) == 0x1.fffffffffffffp-2);
  const Affinity c = affinity(-0.4, 0.0, 0.0, 0.6, 0.0, 0.6);
  REQUIRE(unwrap(AffinityScope::bond().length_score(c)) == 0x1.9999999999999p-2);
  REQUIRE(unwrap(AffinityScope::chemistry().length_score(c)) == 0.0);
  REQUIRE(unwrap(AffinityScope::full().length_score(c)) == 0x1.9999999999999p-3);
}

TEST_CASE("scope::AffinityScope reads serde's positional array of six flags") {
  REQUIRE(round_trip<AffinityScope>("[true,false,false,true,false,true]") ==
          R"({"warmth":true,"trust":false,"intrigue":false,"intimacy":true,"patience":false,)"
          R"("tension":true})");
  const auto rejected = std::to_array<std::string_view>({
      "[true,false,false,true,false]",
      "[true,false,false,true,false,true,false]",
      "[1,false,false,true,false,true]",
  });
  for (const std::string_view text : rejected) {
    REQUIRE_THROWS_AS(from_value<AffinityScope>(parse(text)), Json::exception);
  }
}
