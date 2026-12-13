// SPDX-License-Identifier: MIT
#include "eros/core/tone.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/needs.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

using namespace eros::core;

namespace {

using EventKind::BusinessTrip;
using EventKind::Busy;
using EventKind::Drinking;
using EventKind::JoggingTogether;
using EventKind::OnADate;
using EventKind::Reading;
using EventKind::ScoldedByClient;
using EventKind::ScoldedBySuperior;
using EventKind::ShortTrip;
using EventKind::TempWork;
using EventKind::WantToQuitJob;
using NeedLevel::High;
using NeedLevel::Low;
using NeedLevel::Mid;

Needs needs(NeedLevel emotional, NeedLevel indulgence) {
  return Needs{.social = Mid, .emotional = emotional, .outing = Mid, .indulgence = indulgence};
}

bool close(double a, double b) { return std::abs(a - b) < 1e-12; }

EroticGate gate(std::uint8_t chem_tier) {
  return EroticGate{
      .key = 1.0,
      .compatible = true,
      .cold_war = false,
      .is_virgin = false,
      .chem_tier = chem_tier,
  };
}

// `EroticGate { key, ..gate }`, and the three siblings.
EroticGate with_key(EroticGate g, double key) {
  g.key = key;
  return g;
}

EroticGate with_compatible(EroticGate g, bool compatible) {
  g.compatible = compatible;
  return g;
}

EroticGate with_cold_war(EroticGate g, bool cold_war) {
  g.cold_war = cold_war;
  return g;
}

EroticGate with_virgin(EroticGate g) {
  g.is_virgin = true;
  return g;
}

} // namespace

TEST_CASE("tone::the_spec_table_at_base_005") {
  const Needs calm = needs(Mid, Mid);
  const Needs craving = needs(Mid, High);
  REQUIRE(close(emotional_probability(0.05, std::nullopt, &calm, false), 0.05));
  REQUIRE(close(emotional_probability(0.05, std::nullopt, &calm, true), 0.10));
  REQUIRE(close(emotional_probability(0.05, std::nullopt, &craving, true), 0.30));
  REQUIRE(close(emotional_probability(0.05, true, &craving, true), 0.90));
  REQUIRE(close(emotional_probability(0.05, false, &craving, true), 0.10));
}

TEST_CASE("tone::each_of_the_two_needs_counts_and_they_do_not_stack") {
  for (const Needs& n : std::array{needs(High, Mid), needs(Mid, High), needs(High, High)}) {
    REQUIRE(close(emotional_probability(0.1, std::nullopt, &n, false), 0.3));
  }
}

TEST_CASE("tone::the_other_levels_and_needs_do_not_count") {
  Needs n = needs(Low, Low);
  n.social = High;
  n.outing = Low;
  REQUIRE(close(emotional_probability(0.1, std::nullopt, &n, false), 0.1));
  REQUIRE(close(emotional_probability(0.1, std::nullopt, nullptr, false), 0.1));
}

TEST_CASE("tone::capped_at_one_and_zero_stays_zero") {
  const Needs craving = needs(Mid, High);
  REQUIRE(emotional_probability(1.0, true, &craving, true) == 1.0);
  REQUIRE(emotional_probability(0.0, true, &craving, true) == 0.0);
}

TEST_CASE("tone::draw_is_emotional_below_p") {
  REQUIRE(draw(0.3, 0.29) == Tone::Emotional);
  REQUIRE(draw(0.3, 0.3) == Tone::Default);
  REQUIRE(draw(1.0, 0.999'999) == Tone::Emotional);
  REQUIRE(draw(0.0, 0.0) == Tone::Default);
  REQUIRE(as_str(Tone::Emotional) == "emotional");
  REQUIRE(as_str(Tone::Default) == "default");
}

TEST_CASE("tone::she_is_at_work_on_a_temp_job_or_an_idle_business_trip") {
  REQUIRE(at_work(std::nullopt, TempWork));
  REQUIRE(at_work(ShortTrip, TempWork));
  REQUIRE(at_work(BusinessTrip, std::nullopt));
  REQUIRE(!at_work(BusinessTrip, Drinking));
  REQUIRE(!at_work(std::nullopt, std::nullopt));
  for (const EventKind k : std::array{ScoldedBySuperior, ScoldedByClient, WantToQuitJob, Busy}) {
    REQUIRE(!at_work(std::nullopt, k));
  }
  REQUIRE(!at_work(ShortTrip, std::nullopt));
}

TEST_CASE("tone::the_focused_probability_table") {
  using enum Employment;
  // At work: the key, for any employment.
  for (const Employment e : std::array{Free, PartTime, FullTime}) {
    REQUIRE(focused_probability(1.0, std::nullopt, TempWork, e) == std::optional<double>{1.0});
    REQUIRE(focused_probability(0.4, BusinessTrip, std::nullopt, e) == std::optional<double>{0.4});
  }
  // Off work: 1/8 for full_time with no incident, any background, any key above 0.
  for (const double key : std::array{1e-12, 0.4, 1.0}) {
    REQUIRE(focused_probability(key, std::nullopt, std::nullopt, FullTime) ==
            std::optional<double>{0.125});
    REQUIRE(focused_probability(key, ShortTrip, std::nullopt, FullTime) ==
            std::optional<double>{0.125});
  }
  // Off work, an incident under way: no roll, a date and a together kind included.
  for (const EventKind fg : std::array{OnADate, Drinking, JoggingTogether, Reading}) {
    REQUIRE(focused_probability(1.0, std::nullopt, fg, FullTime) == std::nullopt);
  }
  for (const Employment e : std::array{Free, PartTime}) {
    REQUIRE(focused_probability(1.0, std::nullopt, std::nullopt, e) == std::nullopt);
  }
  // The key is the switch.
  for (const double key : std::array{0.0, -0.1}) {
    REQUIRE(focused_probability(key, std::nullopt, TempWork, FullTime) == std::nullopt);
    REQUIRE(focused_probability(key, std::nullopt, std::nullopt, FullTime) == std::nullopt);
  }
}

TEST_CASE("tone::a_focused_draw_and_its_stored_name") {
  REQUIRE(draw_focused(0.125, 0.1249) == Tone::Focused);
  REQUIRE(draw_focused(0.125, 0.125) == Tone::Default);
  REQUIRE(draw_focused(1.0, 0.999'999) == Tone::Focused);
  REQUIRE(as_str(Tone::Focused) == "focused");
}

TEST_CASE("tone::the_common_conditions") {
  REQUIRE(gate(1).open());
  REQUIRE(!with_key(gate(5), 0.0).open());
  REQUIRE(!with_compatible(gate(5), false).open());
  REQUIRE(!with_cold_war(gate(5), true).open());
  REQUIRE(!with_virgin(gate(3)).open());
  REQUIRE(with_virgin(gate(4)).open());
}

TEST_CASE("tone::a_fixed_moment_rolls_against_the_key") {
  REQUIRE(fixed_erotic_probability(with_key(gate(2), 0.4)) == std::optional<double>{0.4});
  REQUIRE(fixed_erotic_probability(with_cold_war(gate(5), true)) == std::nullopt);
  REQUIRE(fixed_erotic_probability(with_virgin(gate(3))) == std::nullopt);
}

TEST_CASE("tone::the_everyday_probability_table") {
  using EventKind::Bathing;
  using EventKind::HavingSexTogether;
  using EventKind::JustHaveSex;
  using EventKind::Masturbating;
  using EventKind::NakedYogaTogether;
  using EventKind::Showering;
  using EventKind::ShoweringTogether;
  using EventKind::Sick;
  using EventKind::Streaking;
  using EventKind::Strip;
  using EventKind::SuddenDesire;
  using EventKind::WantQuarrel;
  const auto p = [](const EroticGate& g, std::optional<bool> addict, std::optional<EventKind> fg) {
    return everyday_erotic_probability(g, addict, fg);
  };
  for (const double key : std::array{1e-12, 0.4, 1.0}) {
    REQUIRE(p(with_key(gate(3), key), true, std::nullopt) == std::optional<double>{0.125});
  }
  REQUIRE(p(gate(2), true, std::nullopt) == std::nullopt);
  REQUIRE(p(gate(5), false, std::nullopt) == std::nullopt);
  REQUIRE(p(gate(5), std::nullopt, std::nullopt) == std::nullopt);
  const auto virgin = [](std::uint8_t chem_tier) { return with_virgin(gate(chem_tier)); };
  REQUIRE(p(virgin(3), true, std::nullopt) == std::nullopt);
  REQUIRE(p(virgin(4), true, std::nullopt) == std::optional<double>{0.125});
  for (const EroticGate& g : std::array{
           with_key(gate(5), 0.0),
           with_compatible(gate(5), false),
           with_cold_war(gate(5), true),
       }) {
    REQUIRE(p(g, true, std::nullopt) == std::nullopt);
  }
  for (const EventKind fg : std::array{
           SuddenDesire,
           Strip,
           Streaking,
           JustHaveSex,
           Masturbating,
           HavingSexTogether,
           ShoweringTogether,
           NakedYogaTogether,
       }) {
    REQUIRE(p(gate(3), true, fg) == std::optional<double>{0.125});
  }
  for (const EventKind fg : std::array{
           WantQuarrel,
           Sick,
           Showering,
           Bathing,
           TempWork,
           JoggingTogether,
           OnADate,
       }) {
    REQUIRE(p(gate(5), true, fg) == std::nullopt);
  }
}

TEST_CASE("tone::mean_rolls_only_in_a_cold_war") {
  REQUIRE(mean_probability(0.4, true) == std::optional<double>{0.4});
  REQUIRE(mean_probability(1.0, true) == std::optional<double>{1.0});
  REQUIRE(mean_probability(1.0, false) == std::nullopt);
  for (const double key : std::array{0.0, -0.1}) {
    REQUIRE(mean_probability(key, true) == std::nullopt);
  }
}

TEST_CASE("tone::drowsy_rolls_when_she_just_woke_with_nothing_under_way") {
  REQUIRE(drowsy_probability(0.4, true, std::nullopt) == std::optional<double>{0.4});
  REQUIRE(drowsy_probability(1.0, false, std::nullopt) == std::nullopt);
  for (const EventKind fg : std::array{Reading, TempWork, OnADate}) {
    REQUIRE(drowsy_probability(1.0, true, fg) == std::nullopt);
  }
  for (const double key : std::array{0.0, -0.1}) {
    REQUIRE(drowsy_probability(key, true, std::nullopt) == std::nullopt);
  }
  REQUIRE(WOKE_WITHIN_HOURS == 12);
  REQUIRE(EventKind_WAKES_FROM ==
          std::array{EventKind::AsleepTogether, EventKind::HavingSexTogether});
}

TEST_CASE("tone::the_templates_and_names_of_the_two_tones") {
  REQUIRE((on_emotional_template(Tone::Drowsy) && !on_emotional_template(Tone::Mean)));
  REQUIRE((on_focused_template(Tone::Mean) && on_focused_template(Tone::Focused)));
  for (const Tone t : std::array{Tone::Default, Tone::Emotional, Tone::Erotic, Tone::Drowsy}) {
    REQUIRE(!on_focused_template(t));
  }
  REQUIRE(as_str(Tone::Mean) == "mean");
  REQUIRE(as_str(Tone::Drowsy) == "drowsy");
}

TEST_CASE("tone::erotic_is_built_on_the_emotional_template") {
  REQUIRE(on_emotional_template(Tone::Erotic));
  REQUIRE(on_emotional_template(Tone::Emotional));
  REQUIRE(!on_emotional_template(Tone::Focused));
  REQUIRE(!on_emotional_template(Tone::Default));
  REQUIRE(as_str(Tone::Erotic) == "erotic");
  REQUIRE((won(0.125, 0.1249) && !won(0.125, 0.125) && !won(0.0, 0.0)));
}

TEST_CASE("tone::Tone as_str gives the stored name of every tone") {
  constexpr auto names = std::to_array<std::pair<Tone, std::string_view>>({
      {Tone::Default, "default"},
      {Tone::Emotional, "emotional"},
      {Tone::Focused, "focused"},
      {Tone::Erotic, "erotic"},
      {Tone::Mean, "mean"},
      {Tone::Drowsy, "drowsy"},
  });
  for (const auto& [tone, name] : names) {
    REQUIRE(as_str(tone) == name);
  }
}

TEST_CASE("tone::The everyday draw refuses an incident of the thrill group") {
  for (const EventKind fg : std::array{
           EventKind::SurfingTogether,
           EventKind::DiscoTogether,
           EventKind::HuntingTogether,
       }) {
    REQUIRE(together_group(fg) == ActionGroup::Thrill);
    REQUIRE(everyday_erotic_probability(gate(5), true, fg) == std::nullopt);
  }
}
