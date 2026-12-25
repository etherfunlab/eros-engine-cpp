// SPDX-License-Identifier: MIT
// Upstream's tests of `needs_line` and `event_when_text` (`prompt.rs`), and derived cases of the
// persona clock.
#include "prompt/prompt.hpp"
#include "support/prompt_fixtures.hpp"

#include "eros/core/needs.hpp"
#include "eros/core/time.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>

namespace {

using namespace eros::server::testing;
namespace core = eros::core;
namespace prompt = eros::server::prompt;
using core::Duration;
using core::Habits;
using core::Needs;
using enum core::NeedLevel;
using prompt::event_when_text;
using prompt::needs_line;

// Nothing to say but what she craves.
constexpr Needs CRAVING{.social = Mid, .emotional = Mid, .outing = Mid, .indulgence = High};

} // namespace

TEST_CASE("prompt_state::needs_line_words_and_order") {
  const auto all = [](core::NeedLevel l) {
    return Needs{.social = l, .emotional = l, .outing = Mid, .indulgence = Mid};
  };
  CHECK(needs_line(all(Mid), {}, 0.0) == std::nullopt);
  CHECK(needs_line(all(Low), {}, 0.0) == "不想跟人打交道；心里挺满足");
  CHECK(needs_line(all(High), {}, 0.0) == "想找人说说话；很想被在乎");
  CHECK(needs_line({.social = High, .emotional = Low, .outing = Mid, .indulgence = Mid}, {}, 0.0) ==
        "想找人说说话；心里挺满足");
}

TEST_CASE("prompt_state::needs_line_outing_and_indulgence") {
  const auto with = [](core::NeedLevel outing, core::NeedLevel indulgence) {
    return Needs{.social = High, .emotional = Mid, .outing = outing, .indulgence = indulgence};
  };
  const Habits unset;
  const Habits all_false{
      .smoking = false,
      .alcoholic = false,
      .drug = false,
      .coffee = false,
      .gluttony = false,
  };
  const Habits drinker{.alcoholic = true};
  for (const auto& [n, h, want] : std::to_array<std::tuple<Needs, Habits, std::string_view>>({
           {with(Low, Mid), unset, "想找人说说话；只想待在屋里"},
           {with(High, Mid), unset, "想找人说说话；想出门走走"},
           {with(Mid, Low), unset, "想找人说说话"},
           {with(Mid, Low), drinker, "想找人说说话"},
           {with(Mid, High), unset, "想找人说说话；很想放纵一下"},
           {with(Mid, High), all_false, "想找人说说话；很想放纵一下"},
           {with(Mid, High), drinker, "想找人说说话；很想喝一杯"},
       })) {
    for (const double pick : {0.0, 0.5, 0.999, 1.0}) {
      CHECK(needs_line(n, h, pick) == want);
    }
  }
}

// `hotpot_and_ice_name_their_cravings`, `milk_tea_names_its_craving`, `cooking_names_its_craving`,
// `a_craving_names_one_habit`, `a_craving_can_be_for_good_food`,
// `a_high_indulgence_may_name_a_taste` and the reader of `drinkers_and_eros_first_read_their_keys`.
TEST_CASE("prompt_state::a_craving_names_one_habit") {
  const Habits both{.hotpot = true, .ice = true};
  const Habits ice_and_milk_tea{.ice = true, .milk_tea = true};
  const Habits eleven{
      .smoking = true,
      .alcoholic = true,
      .drug = true,
      .coffee = true,
      .gluttony = true,
      .sugar = true,
      .salty = true,
      .spicy = true,
      .hotpot = true,
      .ice = true,
      .milk_tea = true,
  };
  Habits twelve = eleven;
  twelve.cooking = true;
  const Habits four{.smoking = true, .alcoholic = true, .drug = true, .coffee = true};
  Habits five = four;
  five.gluttony = true;
  const Habits smoke_and_weed{.smoking = true, .alcoholic = false, .drug = true};
  const Habits tastes{.sugar = true, .salty = true, .spicy = true, .diet = true};
  const Habits in_drinkers = prompt::persona_habits(with_art(R"({"setting": "drinkers"})"));
  const Habits in_drinkers_sober =
      prompt::persona_habits(with_art(R"({"setting": "drinkers", "alcoholic": false})"));
  const Habits nowhere = prompt::persona_habits(with_art("{}"));
  const Habits glut{.gluttony = true, .sugar = true};
  for (const auto& [h, pick, want] : std::to_array<std::tuple<Habits, double, std::string_view>>({
           {{.hotpot = true}, 0.5, "很想吃顿火锅"},
           {{.ice = true}, 0.5, "很想吃点冰的"},
           {both, 0.0, "很想吃顿火锅"},
           {both, 0.99, "很想吃点冰的"},
           {{.milk_tea = true}, 0.5, "很想喝杯奶茶"},
           {ice_and_milk_tea, 0.0, "很想吃点冰的"},
           {ice_and_milk_tea, 0.99, "很想喝杯奶茶"},
           {{.milk_tea = false}, 0.5, "很想放纵一下"},
           {{.cooking = true}, 0.5, "很想下厨做顿饭"},
           {eleven, 0.0, "很想抽根烟"},
           {eleven, 0.99, "很想喝杯奶茶"},
           {twelve, 0.99, "很想下厨做顿饭"},
           {four, 0.0, "很想抽根烟"},
           {four, 0.24, "很想抽根烟"},
           {four, 0.25, "很想喝一杯"},
           {four, 0.49, "很想喝一杯"},
           {four, 0.5, "很想抽口大麻"},
           {four, 0.74, "很想抽口大麻"},
           {four, 0.75, "很想喝杯咖啡"},
           {four, 1.0, "很想喝杯咖啡"},
           {smoke_and_weed, 0.49, "很想抽根烟"},
           {smoke_and_weed, 0.5, "很想抽口大麻"},
           {{.coffee = true}, 0.0, "很想喝杯咖啡"},
           {five, 0.0, "很想抽根烟"},
           {five, 0.2, "很想喝一杯"},
           {five, 0.4, "很想抽口大麻"},
           {five, 0.6, "很想喝杯咖啡"},
           {five, 0.8, "很想吃顿好的"},
           {five, 1.0, "很想吃顿好的"},
           {{.gluttony = true}, 0.0, "很想吃顿好的"},
           {tastes, 0.0, "很想吃点甜的"},
           {tastes, 0.5, "很想吃点咸的"},
           {tastes, 0.99, "很想吃点辣的"},
           {glut, 0.0, "很想吃顿好的"},
           {glut, 0.5, "很想吃点甜的"},
           {{.diet = true}, 0.0, "很想放纵一下"},
           {in_drinkers, 0.5, "很想喝一杯"},
           {in_drinkers_sober, 0.5, "很想放纵一下"},
           {nowhere, 0.5, "很想放纵一下"},
       })) {
    CHECK(needs_line(CRAVING, h, pick) == want);
  }
}

TEST_CASE("prompt_state::event_when_text_under_way_and_ended") {
  const core::Timestamp now = utc(2026, 10, 23, 8, 0, 0);
  const auto h = [](std::int64_t n) { return Duration::hours(n); };
  const auto m = [](std::int64_t n) { return Duration::minutes(n); };
  CHECK(event_when_text(now - h(72), now + h(50), now) == "3 天前开始，约 2 天后结束");
  CHECK(event_when_text(now - h(72), now - h(70), now) == "3 天前开始，持续 2 小时");
  CHECK(event_when_text(now - m(30), now + m(30), now) == "不到 1 小时前开始，不到 1 小时后结束");
  CHECK(event_when_text(now - h(5), now - h(5) + m(40), now) == "5 小时前开始，持续不到 1 小时");
  // Derived: an event that ends this instant has ended.
  CHECK(event_when_text(now - h(2), now, now) == "2 小时前开始，持续 2 小时");
}

// Derived: `event_when_text` counts elapsed time and never names a day, so the same event reads the
// same just before and just after her midnight, which the persona clock does cross.
TEST_CASE("prompt_state::event_when_text_and_the_persona_clock_either_side_of_midnight") {
  const core::Timestamp before = utc(2026, 11, 28, 15, 59, 0); // 23:59 in Asia/Shanghai
  const core::Timestamp after = utc(2026, 11, 28, 16, 0, 0);   // 00:00 the next day
  const auto started = before - Duration::minutes(61);
  const auto ends = before + Duration::minutes(121);
  CHECK(event_when_text(started, ends, before) == "1 小时前开始，约 2 小时后结束");
  CHECK(event_when_text(started, ends, after) == "1 小时前开始，约 2 小时后结束");

  const auto persona = with_art(R"({"timezone": "Asia/Shanghai"})");
  CHECK(prompt::persona_local_time(persona, {.now = before}) ==
        "2026-11-28（周六）23:59，" + std::string{prompt::period_cn(23)});
  CHECK(prompt::persona_local_time(persona, {.now = after}) ==
        "2026-11-29（周日）00:00，" + std::string{prompt::period_cn(0)});
  // Without a zone of her own she reads the user's.
  CHECK(
      prompt::persona_local_time(fixture_persona(), {.now = utc(2026, 11, 29, 2, 5, 0),
                                                     .user_timezone = zone("America/New_York")}) ==
      "2026-11-28（周六）21:05，傍晚");
}
