// SPDX-License-Identifier: MIT
// The stage cues of the messages she starts: upstream's own tables, `pipeline/proactive.rs`.
#include "pipeline/proactive_cue.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/time.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace core = eros::core;
namespace proactive = eros::server::pipeline::proactive;
using core::EventKind;
using core::PersonaTraits;
using enum core::EventKind;
using proactive::LifeChoiceCue;
using proactive::LifeChoiceKind;
using proactive::Occasion;

constexpr std::string_view S1 = "对方当时不在场，还不知道这件事。";
constexpr std::string_view S2 = "你拿起手机，想跟对方说说。";

PersonaTraits female() { return PersonaTraits{.female = true}; }

// How an event's message is asked for; an hour long unless it says otherwise.
struct Ask {
  std::optional<EventKind> background = std::nullopt;
  std::uint8_t rung = 1;
  // GCC wants a default on every member a designated initialiser may leave out.
  // NOLINTNEXTLINE(readability-redundant-member-init)
  PersonaTraits traits = {};
  std::optional<std::string_view> tip = std::nullopt;
  bool picture = false;
  bool on_period = false;
  std::int64_t hours = 1;
};

std::string event_cue(EventKind kind, const Ask& ask = {}) {
  Occasion::Event event{
      .event_key = "k",
      .kind = kind,
      .lasts = core::Duration::hours(ask.hours),
      .background = ask.background,
      .on_period = ask.on_period,
  };
  if (ask.picture) {
    event.image.emplace();
  }
  return Occasion(event).cue(ask.rung, ask.traits, ask.tip);
}

std::string choice_cue(LifeChoiceCue cue) {
  return Occasion(Occasion::LifeChoice{cue}).cue(1, PersonaTraits(), std::nullopt);
}

std::string ask_cue(LifeChoiceKind kind) {
  return choice_cue(LifeChoiceCue::Ask{.kind = kind, .anchor_seen = {}});
}

std::string answer_cue(LifeChoiceKind kind, bool accepted) {
  return choice_cue(LifeChoiceCue::Answered{.kind = kind, .accepted = accepted});
}

struct Cue {
  EventKind kind{};
  std::string_view alone;
};

struct Cues {
  EventKind kind{};
  std::string_view alone;
  std::string_view on_a_trip;
  std::string_view together;
};

// The three cues of each kind: on its own, on a trip of hers, and while the two travel together.
void check_cues(const std::vector<Cues>& table, const PersonaTraits& traits) {
  for (const Cues& want : table) {
    CAPTURE(core::as_str(want.kind));
    CHECK(event_cue(want.kind, {.traits = traits}) == want.alone);
    CHECK(event_cue(want.kind, {.background = ShortTrip, .traits = traits}) == want.on_a_trip);
    CHECK(event_cue(want.kind, {.background = TravelingTogether, .traits = traits}) ==
          want.together);
  }
}

} // namespace

TEST_CASE("proactive_cue::incident_cues_say_the_user_was_not_there") {
  const auto cue = [](EventKind kind, std::optional<EventKind> background) {
    return event_cue(kind, {.background = background, .rung = 3, .traits = female()});
  };
  CHECK(cue(GotBumped, std::nullopt) ==
        std::format("（你刚走在路上，被擦撞了一下。{}{}）", S1, S2));
  CHECK(cue(WantQuarrelSuperior, std::nullopt) ==
        std::format("（你现在对上级憋着火，很想跟上级吵一架。{}）", S1));
  CHECK(cue(MissedRide, BusinessTrip) ==
        std::format("（你正在外地出差。你刚没赶上车。{}{}）", S1, S2));
  const std::vector<EventKind> both{
      HitStranger,     HitSuperior,       HitClient,         GotHitByStranger, GotHitBySuperior,
      GotHitByClient,  ScoldedByStranger, ScoldedBySuperior, ScoldedByClient,  GotBumped,
      PoliceEncounter, ExWantsBack,       JustHaveSex,       AnimalEncounter,  BirdEncounter,
      GotLost,         MissedRide,        TempWork,          ExMessage,        Breakup,
      PregnancyScare,  PeriodScare,       Streaking,
  };
  const std::vector<EventKind> first{WantQuarrelStranger, WantQuarrelSuperior, WantQuarrelClient};
  for (const EventKind kind : both) {
    CAPTURE(core::as_str(kind));
    CHECK(cue(kind, std::nullopt).ends_with(std::format("{}{}）", S1, S2)));
    CHECK_FALSE(cue(kind, TravelingTogether).contains(S1));
    CHECK_FALSE(cue(kind, TravelingTogether).contains(S2));
  }
  for (const EventKind kind : first) {
    CAPTURE(core::as_str(kind));
    CHECK(cue(kind, std::nullopt).ends_with(std::format("{}）", S1)));
    CHECK_FALSE(cue(kind, std::nullopt).contains(S2));
    CHECK_FALSE(cue(kind, TravelingTogether).contains(S1));
  }
  // Her period opens the cue and the sentences still close it.
  const std::string on_period =
      event_cue(GotBumped, {.rung = 3, .traits = female(), .on_period = true});
  CHECK(on_period.starts_with("（你正在经期。"));
  CHECK(on_period.ends_with(std::format("{}{}）", S1, S2)));
  // Every other told kind keeps its cue.
  for (const EventKind kind : core::EventKind_ALL) {
    if (std::ranges::contains(both, kind) || std::ranges::contains(first, kind) ||
        !core::is_told(kind, 3, female())) {
      continue;
    }
    CAPTURE(core::as_str(kind));
    CHECK_FALSE(cue(kind, std::nullopt).contains(S1));
  }
}

// A kind that is never told throws, but no kind she tells at any rung does.
TEST_CASE("proactive_cue::every_kind_she_tells_has_a_cue") {
  for (const PersonaTraits& traits : {PersonaTraits(), female()}) {
    for (const EventKind kind : core::EventKind_ALL) {
      for (std::uint8_t rung = 1; rung <= 3; ++rung) {
        CAPTURE(core::as_str(kind));
        const Ask ask{.rung = rung, .traits = traits, .tip = "傲娇"};
        if (core::is_told(kind, rung, traits)) {
          CHECK_NOTHROW(event_cue(kind, ask));
        }
      }
    }
  }
  for (const EventKind kind : {BrosGathering, SisGathering, TakingSpace, FellOut, OnADate}) {
    CHECK_THROWS_AS(event_cue(kind), std::logic_error);
  }
}

TEST_CASE("proactive_cue::shopping_find_cue_follows_rung_and_tip_personality") {
  struct Find {
    EventKind kind{};
    std::string_view rung_one;
    std::string_view wants;
    std::string_view tipped;
  };
  const std::vector<Find> finds{
      {
          .kind = SawBag,
          .rung_one = "（你在逛街，随手看到一个挺好看的包。）",
          .wants = "（你在逛街，看到一个特别喜欢的包，很想要。）",
          .tipped = "（你在逛街，看到一个特别喜欢的包，很想要。代入你「傲娇」的打赏人格，把这份心动"
                    "告诉对方。）",
      },
      {
          .kind = SawClothes,
          .rung_one = "（你在逛街，随手看到一件挺好看的衣服。）",
          .wants = "（你在逛街，看到一件特别喜欢的衣服，很想要。）",
          .tipped = "（你在逛街，看到一件特别喜欢的衣服，很想要。代入你「傲娇」的打赏人格，把这份心"
                    "动告诉对方。）",
      },
  };
  for (const Find& find : finds) {
    CAPTURE(core::as_str(find.kind));
    CHECK(event_cue(find.kind, {.rung = 1}) == find.rung_one);
    CHECK(event_cue(find.kind, {.rung = 1, .tip = "傲娇"}) == find.rung_one);
    for (const std::uint8_t rung : {std::uint8_t{2}, std::uint8_t{3}}) {
      CHECK(event_cue(find.kind, {.rung = rung}) == find.wants);
      CHECK(event_cue(find.kind, {.rung = rung, .tip = " 傲娇 "}) == find.tipped);
      CHECK(event_cue(find.kind, {.rung = rung, .tip = "  "}) == find.wants);
    }
  }
}

TEST_CASE("proactive_cue::every_told_kind_has_its_cue") {
  const std::vector<Cue> table{
      {.kind = PoliceEncounter, .alone = "（你刚在外面被警察拦下来问话。）"},
      {.kind = AnimalEncounter, .alone = "（你刚在路上遇到了一只小动物。）"},
      {.kind = HitStranger, .alone = "（你刚动手打了一个路人。）"},
      {.kind = HitSuperior, .alone = "（你刚动手打了上级。）"},
      {.kind = HitClient, .alone = "（你刚动手打了一个客户。）"},
      {.kind = SuddenDesire, .alone = "（你突然很想要。）"},
      {.kind = Showering, .alone = "（你准备去洗澡了。）"},
      {.kind = Bathing, .alone = "（你正在泡澡。）"},
      {.kind = OnTheWay, .alone = "（你正在赶路。）"},
      {.kind = TempWork, .alone = "（你刚临时接到一份工作，得马上去处理。）"},
      {.kind = ExMessage, .alone = "（你的前任刚给你发来消息。）"},
      {.kind = GotHitByStranger, .alone = "（你刚被一个路人打了。）"},
      {.kind = GotHitBySuperior, .alone = "（你刚被上级打了。）"},
      {.kind = GotHitByClient, .alone = "（你刚被一个客户打了。）"},
      {.kind = Breakup, .alone = "（你刚和交往的人分手了。）"},
      {.kind = WorkingOut, .alone = "（你正在健身。）"},
      {.kind = Reading, .alone = "（你正在看书。）"},
      {.kind = Gaming, .alone = "（你正在打游戏。）"},
      {.kind = Unwell, .alone = "（你现在有点不舒服。）"},
      {.kind = Irritable, .alone = "（你现在心里很烦躁。）"},
      {.kind = WantToGoOut, .alone = "（你现在很想出门走走。）"},
      {.kind = WantToGoHome, .alone = "（你现在很想回家。）"},
      {.kind = Period, .alone = "（你的月经来了。）"},
      {
          .kind = PeriodScare,
          .alone = "（按日子月经这两天就该来了，身体却一点动静都没有，你心里有点慌。）",
      },
      {.kind = PregnancyScare, .alone = "（你刚验了孕，验出两条杠，整个人都懵了。）"},
      {.kind = GotBumped, .alone = "（你刚走在路上，被擦撞了一下。）"},
      {.kind = WantQuarrel, .alone = "（你现在心里憋着火，很想跟对方吵一架。）"},
      {.kind = WantQuarrelStranger, .alone = "（你刚在外面被一个路人惹到了，很想跟那人吵一架。）"},
      {.kind = WantQuarrelSuperior, .alone = "（你现在对上级憋着火，很想跟上级吵一架。）"},
      {.kind = WantQuarrelClient, .alone = "（你现在对一个客户憋着火，很想跟那个客户吵一架。）"},
      {.kind = ScoldedByStranger, .alone = "（你刚在外面被一个路人骂了一顿。）"},
      {.kind = ScoldedBySuperior, .alone = "（你刚被上级骂了一顿。）"},
      {.kind = ScoldedByClient, .alone = "（你刚被一个客户骂了一顿。）"},
      {.kind = Busy, .alone = "（你接下来要忙一阵，这段时间顾不上看手机。）"},
      {.kind = InBattle, .alone = "（你接下来要去打一场硬仗，一段时间顾不上手机。）"},
      {.kind = AdmiringScenery, .alone = "（你正在看眼前的风景，看得有点出神。）"},
      {.kind = AdmiringArt, .alone = "（你正在看展，眼前有一件作品让你停了下来。）"},
      {.kind = TakingSelfie, .alone = "（你刚拍了一张自拍，想发给对方看看。）"},
      {.kind = OnTheRoad, .alone = "（你正在路上，这一趟要走好几个小时。）"},
      {.kind = WatchingShow, .alone = "（你正在看一场演出。）"},
      {.kind = BirdEncounter, .alone = "（你刚看到一只鸟停在不远处。）"},
      {.kind = ExWantsBack, .alone = "（你的前任刚来找你，说想复合。）"},
      {.kind = WantToQuitJob, .alone = "（你刚冒出想辞职的念头。）"},
      {.kind = PonderingLife, .alone = "（你刚一个人发呆，在想人生的事。）"},
      {.kind = Streaking, .alone = "（你刚一时兴起，脱光了跑了一圈。）"},
      {.kind = WantToSeeSea, .alone = "（你现在很想去看海。）"},
      {.kind = WantHotSpring, .alone = "（你现在很想去泡温泉。）"},
      {.kind = WantSauna, .alone = "（你现在很想去洗桑拿。）"},
      {.kind = WatchingTv, .alone = "（你正在看电视。）"},
      {.kind = ListeningToRadio, .alone = "（你正在听广播。）"},
      {.kind = ReadingNewspaper, .alone = "（你正在看报纸。）"},
      {.kind = WantToPlayWater, .alone = "（你现在很想去玩水。）"},
      {.kind = WantToSwim, .alone = "（你现在很想去游泳。）"},
      {.kind = GotLost, .alone = "（你刚迷了路，找不到要去的地方。）"},
      {.kind = Drinking, .alone = "（你正在喝酒。）"},
      {.kind = Smoking, .alone = "（你正在抽烟。）"},
      {.kind = SmokingWeed, .alone = "（你正在抽大麻。）"},
      {.kind = JustHaveSex, .alone = "（你刚和人做完爱。）"},
      {.kind = Masturbating, .alone = "（你正在自慰。）"},
      {.kind = MissedRide, .alone = "（你刚没赶上车。）"},
      {.kind = UsingToilet, .alone = "（你正在上厕所。）"},
  };
  for (const Cue& want : table) {
    CAPTURE(core::as_str(want.kind));
    // An incident's cue goes on after its own sentence.
    CHECK(event_cue(want.kind).starts_with(
        want.alone.substr(0, want.alone.size() - std::string_view("）").size())));
  }
  CHECK(event_cue(OutShopping, {.rung = 2, .traits = female()}) ==
        "（你接下来要出门逛街，这段时间顾不上看手机。）");
  CHECK(event_cue(OutShopping) == "（你正在外面逛街。）");
}

TEST_CASE("proactive_cue::a_trip_of_hers_and_one_together") {
  CHECK(event_cue(GotLost, {.background = ShortTrip}) ==
        std::format("（你正在短途旅行。你刚迷了路，找不到要去的地方。{}{}）", S1, S2));
  CHECK(event_cue(GotLost, {.background = TravelingTogether, .on_period = true}) ==
        "（你们一起出来玩，刚迷了路。）");
  CHECK(event_cue(MissedRide, {.background = TravelingTogether}) ==
        "（你们一起出来玩，刚没赶上车。）");
  const std::vector<Cues> vehicles{
      {
          .kind = OnABoat,
          .alone = "（你正在坐船。）",
          .on_a_trip = "（你正在短途旅行。你正在坐船。）",
          .together = "（你们一起出来玩，正在坐船。）",
      },
      {
          .kind = OnACruise,
          .alone = "（你正在游轮上。）",
          .on_a_trip = "（你正在短途旅行。你正在游轮上。）",
          .together = "（你们一起出来玩，正在游轮上。）",
      },
      {
          .kind = OnABus,
          .alone = "（你正在坐大巴。）",
          .on_a_trip = "（你正在短途旅行。你正在坐大巴。）",
          .together = "（你们一起出来玩，正在坐大巴。）",
      },
      {
          .kind = OnATrain,
          .alone = "（你正在坐火车。）",
          .on_a_trip = "（你正在短途旅行。你正在坐火车。）",
          .together = "（你们一起出来玩，正在坐火车。）",
      },
      {
          .kind = OnAPlane,
          .alone = "（你正在飞机上。）",
          .on_a_trip = "（你正在短途旅行。你正在飞机上。）",
          .together = "（你们一起出来玩，正在飞机上。）",
      },
      {
          .kind = Driving,
          .alone = "（你正在开车。）",
          .on_a_trip = "（你正在短途旅行。你正在开车。）",
          .together = "（你们一起出来玩，正开车在路上。）",
      },
  };
  check_cues(vehicles, {});
  const std::vector<Cues> weather{
      {
          .kind = Raining,
          .alone = "（外面下雨了。）",
          .on_a_trip = "（你正在短途旅行。外面下雨了。）",
          .together = "（你们一起出来玩，外面下雨了。）",
      },
      {
          .kind = Snowing,
          .alone = "（外面下雪了。）",
          .on_a_trip = "（你正在短途旅行。外面下雪了。）",
          .together = "（你们一起出来玩，外面下雪了。）",
      },
      {
          .kind = Thundering,
          .alone = "（外面打雷了。）",
          .on_a_trip = "（你正在短途旅行。外面打雷了。）",
          .together = "（你们一起出来玩，外面打雷了。）",
      },
      {
          .kind = OnATaxi,
          .alone = "（你正在出租车上。）",
          .on_a_trip = "（你正在短途旅行。你正在出租车上。）",
          .together = "（你们一起出来玩，正在出租车上。）",
      },
      {
          .kind = OnACarriage,
          .alone = "（你正在马车上。）",
          .on_a_trip = "（你正在短途旅行。你正在马车上。）",
          .together = "（你们一起出来玩，正在马车上。）",
      },
      {
          .kind = DoingMakeup,
          .alone = "（你正在化妆。）",
          .on_a_trip = "（你正在短途旅行。你正在化妆。）",
          .together = "（你们一起出来玩，正在化妆。）",
      },
      {
          .kind = ChangingClothes,
          .alone = "（你正在换衣服。）",
          .on_a_trip = "（你正在短途旅行。你正在换衣服。）",
          .together = "（你们一起出来玩，正在换衣服。）",
      },
      {
          .kind = FlashOfInspiration,
          .alone = "（你突然灵光一闪，有了个点子。）",
          .on_a_trip = "（你正在短途旅行。你突然灵光一闪，有了个点子。）",
          .together = "（你们一起出来玩，你突然灵光一闪，有了个点子。）",
      },
      {
          .kind = Creating,
          .alone = "（你正在创作。）",
          .on_a_trip = "（你正在短途旅行。你正在创作。）",
          .together = "（你们一起出来玩，你正在创作。）",
      },
  };
  check_cues(weather, {});
  CHECK(event_cue(Creating, {.background = Hospitalized, .on_period = true}) ==
        "（你正在住院。你正在经期。你正在创作。）");
}

TEST_CASE("proactive_cue::a_carsick_persona_is_sick_on_three_rides_alone") {
  const PersonaTraits sick{.carsick = true};
  const std::vector<Cues> rides{
      {
          .kind = OnABus,
          .alone = "（你正在坐大巴。你晕车了，有点难受。）",
          .on_a_trip = "（你正在短途旅行。你正在坐大巴。你晕车了，有点难受。）",
          .together = "（你们一起出来玩，正在坐大巴。你晕车了，有点难受。）",
      },
      {
          .kind = OnATaxi,
          .alone = "（你正在出租车上。你晕车了，有点难受。）",
          .on_a_trip = "（你正在短途旅行。你正在出租车上。你晕车了，有点难受。）",
          .together = "（你们一起出来玩，正在出租车上。你晕车了，有点难受。）",
      },
      {
          .kind = OnACarriage,
          .alone = "（你正在马车上。你晕车了，有点难受。）",
          .on_a_trip = "（你正在短途旅行。你正在马车上。你晕车了，有点难受。）",
          .together = "（你们一起出来玩，正在马车上。你晕车了，有点难受。）",
      },
  };
  check_cues(rides, sick);
  for (const EventKind kind :
       {Driving, OnATrain, OnAPlane, OnABoat, OnACruise, OnTheRoad, MissedRide}) {
    for (const std::optional<EventKind> background :
         {std::optional<EventKind>{}, std::optional{ShortTrip}, std::optional{TravelingTogether}}) {
      CHECK(event_cue(kind, {.background = background, .traits = sick}) ==
            event_cue(kind, {.background = background}));
    }
  }
}

TEST_CASE("proactive_cue::a_background_and_her_period_open_the_cue") {
  const std::vector<Cue> states{
      {.kind = Sick, .alone = "你正在生病"},
      {.kind = Period, .alone = "你正在经期"},
      {.kind = Hospitalized, .alone = "你正在住院"},
      {.kind = PostSurgery, .alone = "你刚做完手术，还在恢复"},
      {.kind = BusinessTrip, .alone = "你正在外地出差"},
      {.kind = ShortTrip, .alone = "你正在短途旅行"},
      {.kind = LongTrip, .alone = "你正在长途旅行"},
      {.kind = HometownVisit, .alone = "你正在老家"},
  };
  for (const Cue& state : states) {
    CHECK(event_cue(Reading, {.background = state.kind}) ==
          std::format("（{}。你正在看书。）", state.alone));
  }
  CHECK(
      event_cue(PeriodScare, {.background = BusinessTrip}) ==
      std::format(
          "（你正在外地出差。按日子月经这两天就该来了，身体却一点动静都没有，你心里有点慌。{}{}）",
          S1, S2));
  CHECK(event_cue(AnimalEncounter, {.background = BusinessTrip, .on_period = true}) ==
        std::format("（你正在外地出差。你正在经期。你刚在路上遇到了一只小动物。{}{}）", S1, S2));
  CHECK(event_cue(AnimalEncounter, {.on_period = true}) ==
        std::format("（你正在经期。你刚在路上遇到了一只小动物。{}{}）", S1, S2));
}

TEST_CASE("proactive_cue::a_strip_and_a_selfie_with_their_pictures") {
  CHECK(proactive::event_clothing(Strip, std::nullopt) == "刚把衣服脱了");
  CHECK(proactive::event_clothing(Strip, "红色旗袍") == "刚把「红色旗袍」脱了");
  CHECK(proactive::event_clothing(Reading, "睡衣") == "睡衣");
  CHECK(proactive::event_clothing(Reading, std::nullopt) == std::nullopt);
  CHECK(event_cue(Strip, {.picture = true}) == "（你刚脱掉衣服拍了一张，发给了对方。）");
  CHECK(event_cue(Strip) == "（你刚脱了衣服，想让对方看看。）");
  CHECK(event_cue(TakingSelfie, {.picture = true}) == "（你刚拍了一张自拍，发给了对方。）");
  CHECK(event_cue(TakingSelfie) == "（你刚拍了一张自拍，想发给对方看看。）");
  CHECK(event_cue(TakingSelfie, {.background = Hospitalized, .picture = true}) ==
        "（你正在住院。你刚拍了一张自拍，发给了对方。）");
  for (const EventKind kind : {Reading, AdmiringScenery, SawBag}) {
    CHECK(event_cue(kind, {.rung = 2, .picture = true}) == event_cue(kind, {.rung = 2}));
  }
}

TEST_CASE("proactive_cue::a_background_cue_carries_its_length") {
  CHECK(event_cue(Sick, {.hours = 30}) == "（你生病了，大概要 30 小时才会好。）");
  CHECK(event_cue(Hospitalized, {.hours = 72}) == "（你刚住进医院，大概要住 3 天。）");
  CHECK(event_cue(PostSurgery, {.hours = 120}) == "（你刚做完一场手术，大概要恢复 5 天。）");
  CHECK(event_cue(BusinessTrip, {.hours = 24}) == "（你刚出发去外地出差，要待 24 小时。）");
  CHECK(event_cue(ShortTrip, {.hours = 48}) == "（你刚出发去短途旅行，要玩 2 天。）");
  CHECK(event_cue(LongTrip, {.hours = 168}) == "（你刚出发去长途旅行，要去 7 天。）");
  CHECK(event_cue(HometownVisit, {.hours = 72}) == "（你刚动身回老家，要待 3 天。）");
}

TEST_CASE("proactive_cue::the_life_choice_cues_are_exact") {
  using K = LifeChoiceKind;
  struct Choice {
    K kind{};
    std::string_view asked;
    std::string_view yes;
    std::string_view no;
  };
  const std::vector<Choice> table{
      {
          .kind = K::SleepTogether,
          .asked = "（你们最近越来越亲密，你很想和对方更进一步。你决定主动开口，问对方愿不愿意和你"
                   "上床，希望对方给你一个答复。）",
          .yes = "（对方答应了你的邀请。）",
          .no = "（对方拒绝了你的邀请，你有点失落。）",
      },
      {
          .kind = K::Propose,
          .asked =
              "（你越来越确定想和对方共度一生。你决定郑重地向对方求婚，希望对方给你一个答复。）",
          .yes = "（对方答应了你的求婚。）",
          .no = "（对方拒绝了你的求婚，你心里很难受。）",
      },
      {
          .kind = K::BatheTogether,
          .asked = "（你们最近越来越亲密，你很想和对方一起洗个澡。你决定主动开口，问对方愿不愿意和"
                   "你一起洗，希望对方给你一个答复。）",
          .yes = "（对方答应了和你一起洗澡，你们现在一起泡在浴缸里。）",
          .no = "（对方没有答应和你一起洗澡，你有点失落。）",
      },
      {
          .kind = K::Confess,
          .asked = "（你发现自己喜欢上对方了。你决定郑重地向对方告白，问对方愿不愿意和你在一起，希"
                   "望对方给你一个答复。）",
          .yes = "（对方答应了你的告白。）",
          .no = "（对方拒绝了你的告白，你心里很难受。）",
      },
      {
          .kind = K::PartnerUp,
          .asked = "（你越来越觉得对方是值得托付的人。你决定郑重地提出和对方结成伙伴，希望对方给你"
                   "一个答复。）",
          .yes = "（对方答应了和你结成伙伴。）",
          .no = "（对方没有答应和你结成伙伴，你有点失落。）",
      },
      {
          .kind = K::BreakUp,
          .asked = "（这段冷战让你心灰意冷。你决定郑重地向对方提出分手，希望对方给你一个答复。）",
          .yes = "（对方同意了分手。）",
          .no = "（对方不同意分手，你们还在冷战。）",
      },
      {
          .kind = K::FallAsleepTogether,
          .asked = "（你们最近越来越亲近，你很想今晚和对方睡在一起，只是躺在一起睡觉。你决定主动开"
                   "口，问对方愿不愿意，希望对方给你一个答复。）",
          .yes = "（对方答应了，你们现在一起躺下睡觉。）",
          .no = "（对方拒绝了你的邀请，你有点失落。）",
      },
      {
          .kind = K::BailOut,
          .asked = "（你刚才被警察拦下问话，结果被抓了。你联系对方，问对方愿不愿意来保释你，希望对"
                   "方给你一个答复。）",
          .yes = "（对方答应保释你，你被放出来了。）",
          .no = "（对方没有保释你。你被带走了，要关上十二个小时，这段时间你联系不上对方。）",
      },
  };
  for (const Choice& want : table) {
    CHECK(ask_cue(want.kind) == want.asked);
    CHECK(answer_cue(want.kind, true) == want.yes);
    CHECK(answer_cue(want.kind, false) == want.no);
  }
  CHECK(ask_cue(K::EatTogether) == "（你们最近相处得很舒服，你想和对方一起吃顿饭。你决定主动开口，"
                                   "约对方一起吃饭，希望对方给你一个答复。）");
  CHECK(ask_cue(K::FormalDinner) == "（你们最近越来越亲密，你很想和对方好好吃一顿正式的大餐。你决定"
                                    "主动开口，约对方一起去，希望对方给你一个答复。）");
  CHECK(choice_cue(LifeChoiceCue::ShowerAgreed{}) ==
        "（对方答应了和你一起洗澡，你们现在一起站在花洒下。）");
  CHECK(choice_cue(LifeChoiceCue::TravelAgreed{.hours = 72}) ==
        "（对方答应了和你一起去旅行，你们接下来要一起玩 3 天。）");
  // The retired kind is never asked or answered, and an accepted trip has a cue of its own.
  CHECK_THROWS_AS(ask_cue(K::AskForSpace), std::logic_error);
  CHECK_THROWS_AS(answer_cue(K::AskForSpace, false), std::logic_error);
  CHECK_THROWS_AS(answer_cue(K::TravelTogether, true), std::logic_error);
}

TEST_CASE("proactive_cue::openers_names_and_erotic_moments") {
  const auto cue = [](const Occasion& why) { return why.cue(1, PersonaTraits(), std::nullopt); };
  const core::NaiveDate date;
  CHECK(cue(Occasion::Holiday{.local_date = date, .holidays = {}}) == proactive::OPEN_CUE);
  CHECK(cue(Occasion::Birthday{date}) == proactive::OPEN_CUE);
  CHECK(cue(Occasion::JustOpened{"k"}) == proactive::OPEN_CUE);
  CHECK(cue(Occasion::CheckIn{"k"}) == proactive::CHECK_IN_CUE);
  CHECK(cue(Occasion::FirstMeet{"k"}) == "（你们还没聊过。对方刚打开和你的聊天，还没说话。）");
  CHECK(cue(Occasion::Returning{.open_key = "k", .gap_days = 0}) ==
        "（对方隔了不到一天又打开和你的聊天，还没说话。）");
  CHECK(cue(Occasion::Returning{.open_key = "k", .gap_days = 12}) ==
        "（对方隔了 12 天又打开和你的聊天，还没说话。）");
  CHECK(cue(Occasion::ColdWar{}) ==
        "（你对对方的耐心被磨光了。你决定不再给对方好脸色，告诉对方你现在不想好好说话。）");

  const auto event = [](EventKind kind) {
    return Occasion(Occasion::Event{.event_key = "k", .kind = kind, .lasts = {}});
  };
  const auto choice = [](LifeChoiceCue what) { return Occasion(Occasion::LifeChoice{what}); };
  const auto answered = [&](LifeChoiceKind kind, bool accepted) {
    return choice(LifeChoiceCue::Answered{.kind = kind, .accepted = accepted});
  };
  CHECK(Occasion(Occasion::Holiday{.local_date = date, .holidays = {}}).name() == "holiday");
  CHECK(Occasion(Occasion::Birthday{date}).name() == "birthday");
  CHECK(Occasion(Occasion::FirstMeet{"k"}).name() == "first_meet");
  CHECK(Occasion(Occasion::Returning{.open_key = "k"}).name() == "returning");
  CHECK(Occasion(Occasion::JustOpened{"k"}).name() == "just_opened");
  CHECK(Occasion(Occasion::CheckIn{"k"}).name() == "check_in");
  CHECK(event(Reading).name() == "event");
  CHECK(answered(LifeChoiceKind::Propose, true).name() == "life_choice");
  CHECK(Occasion(Occasion::ColdWar{}).name() == "cold_war");

  CHECK(event(SuddenDesire).erotic_moment());
  CHECK_FALSE(event(Strip).erotic_moment());
  CHECK(choice(LifeChoiceCue::ShowerAgreed{}).erotic_moment());
  CHECK(answered(LifeChoiceKind::SleepTogether, true).erotic_moment());
  CHECK(answered(LifeChoiceKind::BatheTogether, true).erotic_moment());
  CHECK_FALSE(answered(LifeChoiceKind::SleepTogether, false).erotic_moment());
  CHECK_FALSE(answered(LifeChoiceKind::FallAsleepTogether, true).erotic_moment());
  CHECK_FALSE(choice(LifeChoiceCue::Ask{.kind = LifeChoiceKind::SleepTogether, .anchor_seen = {}})
                  .erotic_moment());
  CHECK_FALSE(Occasion(Occasion::ColdWar{}).erotic_moment());
}
