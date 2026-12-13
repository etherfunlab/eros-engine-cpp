// SPDX-License-Identifier: MIT
#include "eros/core/affinity.hpp"
#include "eros/core/ghost.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>

using namespace eros::core;

namespace {

Uuid uuid_of(std::string_view text) {
  const auto parsed = Uuid::parse(text);
  if (!parsed) {
    throw std::logic_error("test UUID does not parse");
  }
  return *parsed;
}

Affinity aff(double intrigue, double patience, double tension, std::int32_t ghost_streak) {
  const Timestamp now = utc_now();
  return Affinity{
      .id = uuid_of("00000000-0000-4000-8000-000000000001"),
      .session_id = uuid_of("00000000-0000-4000-8000-000000000002"),
      .user_id = uuid_of("00000000-0000-4000-8000-000000000003"),
      .instance_id = uuid_of("00000000-0000-4000-8000-000000000004"),
      .warmth = 0.3,
      .trust = 0.2,
      .intrigue = intrigue,
      .intimacy = 0.0,
      .patience = patience,
      .tension = tension,
      .warmth_grade = 2,
      .patience_grade = 2,
      .ghost_streak = ghost_streak,
      .last_ghost_at = std::nullopt,
      .total_ghosts = 0,
      .feeling_clause = std::nullopt,
      .feeling_clause_at = std::nullopt,
      .relationship = Relationship(),
      .created_at = now,
      .updated_at = now,
  };
}

} // namespace

TEST_CASE("ghost::never_ghost_when_message_count_below_10") {
  const Affinity a = aff(0.0, 0.0, 1.0, 0); // would normally ghost
  const GhostSignals s{
      .message_count = 5,
      .hours_since_last_ghost = std::nullopt,
  };
  REQUIRE(decide(a, s) == GhostDecision::Reply);
}

TEST_CASE("ghost::never_ghost_two_in_a_row") {
  const Affinity a = aff(0.0, 0.0, 1.0, 2);
  const GhostSignals s{
      .message_count = 50,
      .hours_since_last_ghost = 0.5,
  };
  REQUIRE(decide(a, s) == GhostDecision::Reply);
}

TEST_CASE("ghost::cooldown_blocks_ghost_within_one_hour") {
  const Affinity a = aff(0.0, 0.0, 1.0, 1);
  const GhostSignals s{
      .message_count = 50,
      .hours_since_last_ghost = 0.5,
  };
  REQUIRE(decide(a, s) == GhostDecision::Reply);
}

TEST_CASE("ghost::ghost_when_score_above_threshold_post_protection") {
  // ghost_score = (1-0.1)*0.4 + (1-0.1)*0.4 + 0.5*0.2 = 0.36 + 0.36 + 0.1 = 0.82
  // base threshold 0.65 → ghost
  const Affinity a = aff(0.1, 0.1, 0.5, 0);
  const GhostSignals s{
      .message_count = 50,
      .hours_since_last_ghost = std::nullopt,
  };
  REQUIRE(decide(a, s) == GhostDecision::Ghost);
}

TEST_CASE("ghost::raised_threshold_after_prior_ghost_blocks_mid_score") {
  // ghost_score = (1-0.5)*0.4 + (1-0.5)*0.4 + 0.0*0.2 = 0.4
  // base 0.65 → would NOT ghost; post-ghost 0.85 → would NOT ghost
  const Affinity a = aff(0.5, 0.5, 0.0, 1);
  const GhostSignals s{
      .message_count = 50,
      .hours_since_last_ghost = 2.0,
  };
  REQUIRE(decide(a, s) == GhostDecision::Reply);
}

TEST_CASE("ghost::high_score_blocked_by_post_ghost_higher_threshold") {
  // ghost_score = (1-0.05)*0.4 + (1-0.05)*0.4 + 0.0*0.2 = 0.76
  // base 0.65 → would ghost; post-ghost 0.85 → would NOT ghost (0.76 < 0.85)
  const Affinity a = aff(0.05, 0.05, 0.0, 1);
  const GhostSignals s{
      .message_count = 50,
      .hours_since_last_ghost = 2.0,
  };
  REQUIRE(decide(a, s) == GhostDecision::Reply);
}

TEST_CASE("ghost::raised_threshold_never_decays_with_time") {
  // Same affinity as `ghost_when_score_above_threshold_post_protection`
  // (score 0.82, ghosts at the 0.65 base threshold), but this session has
  // ghosted before — a month ago. 0.82 < 0.85, so it still must not ghost.
  //
  // Pins the property the docs state: the branch tests only
  // `hours_since_last_ghost.is_some()`, with no upper cutoff, and
  // `last_ghost_at` is never cleared — so the bar stays raised for the
  // life of the session. A decay window added here would silently make
  // ghost-mechanics.md wrong.
  const Affinity a = aff(0.1, 0.1, 0.5, 0);
  for (const double hours : {2.0, 24.0, 720.0}) {
    const GhostSignals s{
        .message_count = 50,
        .hours_since_last_ghost = hours,
    };
    // score 0.82 must stay below the raised 0.85 bar
    REQUIRE(decide(a, s) == GhostDecision::Reply);
  }
}

TEST_CASE("ghost::ghost_score_formula") {
  const Affinity a = aff(0.4, 0.6, 0.5, 0);
  const double expected = ((1.0 - 0.4) * 0.4) + ((1.0 - 0.6) * 0.4) + (0.5 * 0.2);
  REQUIRE(std::abs(score(a) - expected) < 1e-9);
}

TEST_CASE("ghost::ghost_permitted_false_when_message_count_below_10") {
  const Affinity a = aff(0.1, 0.1, 0.5, 0);
  const GhostSignals s{
      .message_count = 5,
      .hours_since_last_ghost = std::nullopt,
  };
  REQUIRE(!ghost_permitted(a, s));
}

TEST_CASE("ghost::ghost_permitted_false_on_streak") {
  const Affinity a = aff(0.1, 0.1, 0.5, 2); // ghost_streak read from &Affinity
  const GhostSignals s{
      .message_count = 50,
      .hours_since_last_ghost = 5.0,
  };
  REQUIRE(!ghost_permitted(a, s));
}

TEST_CASE("ghost::ghost_permitted_false_within_cooldown") {
  const Affinity a = aff(0.1, 0.1, 0.5, 0);
  const GhostSignals s{
      .message_count = 50,
      .hours_since_last_ghost = 0.5,
  };
  REQUIRE(!ghost_permitted(a, s));
}

TEST_CASE("ghost::ghost_permitted_true_when_clear") {
  const Affinity a = aff(0.1, 0.1, 0.5, 0);
  const GhostSignals s{
      .message_count = 50,
      .hours_since_last_ghost = 5.0,
  };
  REQUIRE(ghost_permitted(a, s));
}

TEST_CASE("ghost::negative_intrigue_and_tension_score_as_zero") {
  // aff(intrigue, patience, tension, ghost_streak)
  REQUIRE(score(aff(-0.5, 0.5, -0.3, 0)) == score(aff(0.0, 0.5, 0.0, 0)));
}

TEST_CASE("ghost::the message floor is 10 and the streak and cooldown cuts are inclusive") {
  REQUIRE(GHOST_MIN_MESSAGES == 10);
  const Affinity a = aff(0.1, 0.1, 0.5, 0);
  // Exactly 10 messages: permitted. 9: not.
  REQUIRE(ghost_permitted(a, GhostSignals{.message_count = 10, .hours_since_last_ghost = 5.0}));
  REQUIRE(!ghost_permitted(a, GhostSignals{.message_count = 9, .hours_since_last_ghost = 5.0}));
  // A streak of 1 is allowed, 2 is not.
  REQUIRE(ghost_permitted(aff(0.1, 0.1, 0.5, 1),
                          GhostSignals{.message_count = 50, .hours_since_last_ghost = 5.0}));
  REQUIRE(!ghost_permitted(aff(0.1, 0.1, 0.5, 2),
                           GhostSignals{.message_count = 50, .hours_since_last_ghost = 5.0}));
  // Exactly one hour since the last ghost: permitted; just under: not.
  REQUIRE(ghost_permitted(a, GhostSignals{.message_count = 50, .hours_since_last_ghost = 1.0}));
  REQUIRE(
      !ghost_permitted(a, GhostSignals{.message_count = 50, .hours_since_last_ghost = 0.999999}));
  // No ghost yet: the cooldown does not apply.
  REQUIRE(ghost_permitted(a, GhostSignals{.message_count = 50, .hours_since_last_ghost = {}}));
  // A negative count is below the floor.
  REQUIRE(!ghost_permitted(a, GhostSignals{.message_count = -1, .hours_since_last_ghost = {}}));
}

TEST_CASE("ghost::the thresholds are 0.65 without a prior ghost and 0.85 after one") {
  // Score 0.8 sits between them: intrigue 0.1, patience 0.1, tension 0.4 gives
  // 0.36 + 0.36 + 0.08 = 0.80.
  const Affinity mid = aff(0.1, 0.1, 0.4, 0);
  const GhostSignals fresh{.message_count = 50, .hours_since_last_ghost = {}};
  const GhostSignals ghosted{.message_count = 50, .hours_since_last_ghost = 3.0};
  REQUIRE(decide(mid, fresh) == GhostDecision::Ghost);
  REQUIRE(decide(mid, ghosted) == GhostDecision::Reply);
  // Score 0.92: ghosts through the raised bar too. intrigue 0, patience 0, tension 0.6.
  const Affinity high = aff(0.0, 0.0, 0.6, 0);
  REQUIRE(decide(high, ghosted) == GhostDecision::Ghost);
  // The comparison is strict: a score of exactly the threshold replies.
  const Affinity at_base = aff(0.0, 0.4, 0.05, 0);
  REQUIRE(score(at_base) == 0.65);
  REQUIRE(decide(at_base, fresh) == GhostDecision::Reply);
  const Affinity at_raised = aff(0.0, 0.1, 0.45, 0);
  REQUIRE(score(at_raised) == 0.85);
  REQUIRE(decide(at_raised, ghosted) == GhostDecision::Reply);
}

TEST_CASE("ghost::a NaN reading never ghosts") {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const GhostSignals fresh{.message_count = 50, .hours_since_last_ghost = {}};
  // `f64::max` and `fmax` return the other operand for a NaN, so a NaN intrigue or tension reads
  // as 0; a NaN patience poisons the score, and a NaN compares false against the threshold.
  REQUIRE(score(aff(nan, 0.5, 0.5, 0)) == score(aff(0.0, 0.5, 0.5, 0)));
  REQUIRE(score(aff(0.5, 0.5, nan, 0)) == score(aff(0.5, 0.5, 0.0, 0)));
  REQUIRE(std::isnan(score(aff(0.5, nan, 0.5, 0))));
  REQUIRE(decide(aff(0.5, nan, 0.5, 0), fresh) == GhostDecision::Reply);
}

TEST_CASE("ghost::patience below zero raises the score") {
  // Patience is an endpoint over the bond line and reads lower over a negative one: (1 - patience)
  // is not clamped.
  const Affinity a = aff(0.5, -0.5, 0.0, 0);
  REQUIRE(std::abs(score(a) - ((0.5 * 0.4) + (1.5 * 0.4))) < 1e-9);
}

TEST_CASE("ghost::score matches upstream bit for bit where a fused multiply-add would differ") {
  // Expected bits come from running upstream's `score`; each input is one where fusing any of the
  // three products into the sums changes the last bit.
  REQUIRE(score(aff(0.05, 0.2, 0.3, 0)) == 0x1.851eb851eb852p-1);
  REQUIRE(score(aff(0.05, 0.5, 0.4, 0)) == 0x1.51eb851eb8520p-1);
  REQUIRE(score(aff(0.05, 0.25, 0.95, 0)) == 0x1.bd70a3d70a3d8p-1);
  REQUIRE(score(aff(-0.5, 0.5, -0.3, 0)) == 0x1.3333333333334p-1);
}
