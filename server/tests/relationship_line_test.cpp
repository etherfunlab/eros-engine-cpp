// SPDX-License-Identifier: MIT
// The relationship line of a spoken reply: upstream's cases, and every tier's sentence.
#include "pipeline/relationship_line.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/scope.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace {

using eros::core::Affinity;
using eros::core::AffinityAxis;
using eros::core::AffinityScope;
using eros::server::pipeline::relationship_line;

// Both axes of the bond at `bond`, both of the chemistry at `chemistry`.
Affinity affinity_at(double bond, double chemistry) {
  Affinity out = Affinity::unrecorded();
  out.trust = bond;
  out.intrigue = bond;
  out.intimacy = chemistry;
  out.tension = chemistry;
  return out;
}

} // namespace

TEST_CASE("relationship_line::flattens_axis_subsets_to_halves") {
  const Affinity a = affinity_at(0.0, 0.0);
  const std::string bond =
      "You two are still getting to know each other; keep it light and natural.";
  const std::string chemistry =
      "A faint, unspoken spark exists between you. Keep it subtle — light teasing is allowed, but "
      "do not lean into romance or seduction yet.";
  CHECK(relationship_line(a, AffinityScope::bond()) == bond);
  CHECK(relationship_line(a, AffinityScope::chemistry()) == chemistry);
  // One active axis gives exactly its half's line.
  CHECK(relationship_line(a, AffinityScope::from_axes(std::array{AffinityAxis::Warmth})) == bond);
  CHECK(relationship_line(a, AffinityScope::from_axes(std::array{AffinityAxis::Trust})) ==
        chemistry);
  CHECK(relationship_line(
            a, AffinityScope::from_axes(std::array{AffinityAxis::Warmth, AffinityAxis::Trust})) ==
        bond + " " + chemistry);
  CHECK(relationship_line(a, AffinityScope::full()) == bond + " " + chemistry);
  CHECK(relationship_line(a, AffinityScope::none()) == std::nullopt);
}

TEST_CASE("relationship_line::names_the_negative_labels") {
  CHECK(relationship_line(affinity_at(-0.5, 0.0), AffinityScope::bond()) ==
        "You two harbor deep hostility toward each other; speak with cold contempt, a cutting "
        "edge, and no patience for niceties.");
  CHECK(relationship_line(affinity_at(-0.2, 0.0), AffinityScope::bond()) ==
        "You two do not get along; keep your tone cool, curt, and noticeably short on patience.");
  CHECK(relationship_line(affinity_at(0.0, -0.3), AffinityScope::chemistry()) ==
        "Whatever romantic feeling once existed between you has turned sour, leaving an unsettled "
        "knot. Speak with a cool, faintly bitter undertone — prickly around tenderness, yet "
        "restrained rather than explosive.");
  // Tier -1 is nameless: it speaks as tier 1.
  CHECK(relationship_line(affinity_at(-0.05, -0.05), AffinityScope::full()) ==
        relationship_line(affinity_at(0.0, 0.0), AffinityScope::full()));
}

TEST_CASE("relationship_line::climbs_with_the_scores") {
  // From nothing to the top, each line passes through each of its sentences once, in order.
  constexpr std::array<std::string_view, 5> kBond{"still getting to know", "are friends",
                                                  "close friends", "trust each other deeply",
                                                  "inside out"};
  constexpr std::array<std::string_view, 4> kChemistry{
      "faint, unspoken spark", "growing attraction", "romantic and physical bond",
      "deeply in love"};
  const auto climb = [](const auto& sentences, AffinityScope scope) {
    std::size_t at = 0;
    for (int step = 0; step <= 100; ++step) {
      const double score = step / 100.0;
      const std::string line = relationship_line(affinity_at(score, score), scope).value_or("");
      if (at + 1 < sentences.size() && line.contains(sentences.at(at + 1))) {
        ++at;
      }
      INFO(line);
      REQUIRE(line.contains(sentences.at(at)));
    }
    return at + 1;
  };
  CHECK(climb(kBond, AffinityScope::bond()) == kBond.size());
  CHECK(climb(kChemistry, AffinityScope::chemistry()) == kChemistry.size());
}
