// SPDX-License-Identifier: MIT
// The facts of a turn: what she wears by whom, what of the scene state counts, and the lines the
// picture composer and the wardrobe steward read. The expectations are those of the test module of
// upstream's `pipeline/turn.rs`; what comes from its code alone is marked "Derived".
#include "pipeline/turn.hpp"
#include "pipeline/wardrobe.hpp"
#include "prompt/clothing.hpp"
#include "prompt/prompt.hpp"
#include "support/repo_test.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/store/repo/scene_state.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace {

namespace core = eros::core;
namespace prompt = eros::server::prompt;
namespace turn = eros::server::pipeline::turn;
namespace wardrobe = eros::server::pipeline::wardrobe;
using core::Accessory;
using core::ActionResponse;
using core::EventKind;
using core::Setting;
using core::Undress;
using core::UserAction;
using eros::store::repo::scene_state::SceneBefore;
using eros::store::repo::scene_state::StoredOutfit;
using eros::store::repo::scene_state::StoredPlace;
using eros::store::testing::must;
using turn::Outfit;
using turn::TurnFacts;
using wardrobe::BY_ENGINE;
using wardrobe::BY_PLAN;
using wardrobe::BY_STEWARD;

using Text = std::optional<std::string>;
using Worn = std::optional<Outfit>;

core::ActionPlan plan(Text clothing = std::nullopt) {
  return {
      .action_type = core::ActionType::ReplyText,
      .reply_style = core::ReplyStyle::Neutral,
      .affinity_deltas = core::AffinityDeltas(),
      .energy_cost = 0.0,
      .context_hints = {},
      .reply_mode = std::nullopt,
      .nudges = core::TurnNudges(),
      .clothing = std::move(clothing),
      .image_caption = std::nullopt,
      .image_ref = core::ImageRef::Face,
      .aspect_ratio = std::nullopt,
      .action_response = std::nullopt,
      .refusal_free = false,
  };
}

wardrobe::AskedWear asked(Text fallback) {
  return {.wear = "maid", .engine = std::nullopt, .asked = "x", .fallback = std::move(fallback)};
}

Worn by(std::string clothing, std::string_view who) {
  return Outfit{.clothing = std::move(clothing), .by = who};
}

// Facts whose stored outfit was written `seconds` before the turn's moment.
TurnFacts stored(std::string clothing, Text source, Text wear, std::int64_t seconds) {
  TurnFacts out;
  out.before.outfit = StoredOutfit{
      .clothing = std::move(clothing),
      .source = std::move(source),
      .wear = std::move(wear),
      .seconds_ago = seconds,
  };
  return out;
}

TurnFacts with(TurnFacts facts, Accessory accessory) {
  facts.accessory = accessory;
  return facts;
}

UserAction unit(std::string_view json) { return core::Value::parse(json).get<UserAction>(); }

} // namespace

TEST_CASE("turn::worn_takes_the_first_source_in_order") {
  TurnFacts f{.engine_clothing = "浴巾", .asked = asked("女仆装")};
  CHECK(f.worn(plan("毛衣"), "衬衫") == by("浴巾", BY_ENGINE));
  f.engine_clothing = std::nullopt;
  CHECK(f.worn(plan("毛衣"), "衬衫") == by("毛衣", BY_PLAN));
  CHECK(f.worn(plan(), "衬衫") == by("衬衫", BY_STEWARD));
  CHECK(f.worn(plan(), std::nullopt) == by("女仆装", BY_ENGINE));
  CHECK_FALSE(TurnFacts().worn(plan(), std::nullopt));
  // A blank value wins all the same.
  CHECK(TurnFacts{.engine_clothing = " "}.worn(plan("毛衣"), std::nullopt) == by(" ", BY_ENGINE));
}

TEST_CASE("turn::the_steward_is_needed_only_when_neither_engine_nor_plan_dresses_her") {
  CHECK(TurnFacts().needs_steward(plan()));
  CHECK_FALSE(TurnFacts().needs_steward(plan("毛衣")));
  CHECK_FALSE(TurnFacts{.engine_clothing = "浴巾"}.needs_steward(plan()));
}

TEST_CASE("turn::the_reply_outfit") {
  CHECK(TurnFacts().reply_outfit(plan(), "毛衣") == Text("毛衣"));
  CHECK(TurnFacts().reply_outfit(plan("衬衫"), "毛衣") == Text("衬衫"));
  // A blank winner writes no line and carries nothing.
  CHECK_FALSE(TurnFacts{.engine_clothing = ""}.reply_outfit(plan(), "毛衣"));
  // An accepted ask ends the carry for its turn.
  CHECK_FALSE(TurnFacts{.asked = asked(std::nullopt)}.reply_outfit(plan(), "毛衣"));
  CHECK(TurnFacts{.asked = asked("女仆装")}.reply_outfit(plan(), "毛衣") == Text("女仆装"));
  CHECK(TurnFacts{.undress = Undress::Half}.reply_outfit(plan(), "运动服") ==
        prompt::half_undressed("运动服"));
}

TEST_CASE("turn::the_user_line_leads_with_the_image") {
  TurnFacts f{
      .user_text = "好看吗",
      .user_image =
          turn::UserImage{.described = core::Value::parse(R"({"description":"一只橘猫"})")},
  };
  const std::string line = f.user_line();
  CHECK(line.contains("一只橘猫"));
  CHECK(line.ends_with("\n\n好看吗"));
  f.user_image = turn::UserImage{.described = std::nullopt};
  CHECK(f.user_line() == "[用户发送了一张图片，但内容无法识别]\n\n好看吗");
  f.user_text = "";
  CHECK(f.user_line() == "[用户发送了一张图片，但内容无法识别]\n\n[用户未附文字]");
  CHECK(TurnFacts{.user_text = "好看吗"}.user_line() == "好看吗");
}

TEST_CASE("turn::the_user_line_words_a_naked_fkk_undress_alone") {
  TurnFacts f{
      .user_text = "走吧",
      .action = unit(R"({"type":"walk_together"})"),
      .action_undress = Undress::Naked,
      .action_response = ActionResponse::Accept,
  };
  CHECK(f.user_line() == std::format("（想和你一起散步{0}）走吧\n对方想和你一起散步{0}，你接受了。",
                                     prompt::FKK_NAKED));
  f.action = unit(R"({"type":"jog_together"})");
  f.action_undress = Undress::Half;
  CHECK(f.user_line() == "（想和你一起慢跑）走吧\n对方想和你一起慢跑，你接受了。");
  // An `ask_wear` with `fkk` is worded as the plain ask.
  f.user_text = "换上吧";
  f.action = UserAction{UserAction::AskWear{.style = core::WearStyle::Maid, .name = std::nullopt}};
  CHECK(f.user_line() == "（想让你换上女仆装）换上吧\n对方想让你换上女仆装，你接受了。");
}

TEST_CASE("turn::stored_outfit_is_inside_the_window_at_the_moment_and_not_blank") {
  const auto before = [](std::string clothing, std::int64_t seconds) {
    return stored(std::move(clothing), "plan", std::nullopt, seconds).before;
  };
  const core::Timestamp now = eros::store::testing::at("2026-12-07T12:00:00Z");
  const auto at = [&](std::int64_t seconds, core::Timestamp moment) {
    const auto worn = turn::stored_outfit(before("毛衣", seconds), now);
    return worn ? worn->at(moment) : std::nullopt;
  };
  constexpr std::int64_t kEdge = 2700;
  CHECK(at(kEdge, now) == Text("毛衣"));
  // Derived: whole seconds count, so a part of one is still inside.
  CHECK(at(kEdge, now + core::Duration::microseconds(999'999)) == Text("毛衣"));
  CHECK_FALSE(at(kEdge + 1, now));
  // Asked a second before the turn, it was a second younger.
  CHECK(at(kEdge + 1, now - core::Duration::seconds(1)) == Text("毛衣"));
  // Written after the moment asked of it.
  CHECK(at(60, now - core::Duration::hours(1)) == Text("毛衣"));
  CHECK_FALSE(turn::stored_outfit(before(" ", 60), now));
  CHECK_FALSE(turn::stored_outfit(before("", 60), now));
  CHECK_FALSE(turn::stored_outfit(SceneBefore(), now));
}

TEST_CASE("turn::a_fight_tears_the_line") {
  const TurnFacts torn{.torn = true};
  CHECK(torn.shown_clothing("皮甲") == Text("皮甲，在战斗中被撕破了大半"));
  CHECK(torn.shown_clothing(std::nullopt) == Text("衣服在战斗中被撕破了大半"));
  CHECK(torn.shown_clothing("") == Text("衣服在战斗中被撕破了大半"));
  CHECK(torn.shown_clothing("  ") == Text("衣服在战斗中被撕破了大半"));
  for (const std::string_view naked : {prompt::NOTHING_ON, prompt::COAT_LINE}) {
    CHECK(torn.shown_clothing(naked) == Text(naked));
  }
  CHECK(TurnFacts().shown_clothing("皮甲") == Text("皮甲"));
  CHECK_FALSE(TurnFacts().shown_clothing(std::nullopt));
  CHECK(torn.reply_outfit(plan(), "旗袍") == Text("旗袍，在战斗中被撕破了大半"));
  // Derived: the half undress first, then what the fight did.
  CHECK(TurnFacts{.undress = Undress::Half, .torn = true}.shown_clothing("皮甲") ==
        Text("皮甲，解开了一半，在战斗中被撕破了大半"));
}

TEST_CASE("turn::only_a_fight_in_the_battle_maidens_world_tears") {
  const auto worlds = [](std::array<Setting, 2> settings) { return core::Worlds::of(settings); };
  for (const EventKind kind : {EventKind::FightingTogether, EventKind::SparringTogether}) {
    CHECK(turn::torn_in_fight(Setting::BattleMaidens, kind));
    CHECK_FALSE(turn::torn_in_fight(Setting::Fantasy, kind));
    CHECK_FALSE(turn::torn_in_fight(Setting::BodyCult, kind));
    CHECK(turn::torn_in_fight(worlds({Setting::Modern, Setting::BattleMaidens}), kind));
    CHECK(turn::torn_in_fight(worlds({Setting::BattleMaidens, Setting::Modern}), kind));
    CHECK_FALSE(turn::torn_in_fight(worlds({Setting::Unclothed, Setting::BattleMaidens}), kind));
    CHECK_FALSE(turn::torn_in_fight(worlds({Setting::BattleMaidens, Setting::Unclothed}), kind));
    CHECK_FALSE(turn::torn_in_fight(worlds({Setting::Modern, Setting::Fantasy}), kind));
  }
  CHECK_FALSE(turn::torn_in_fight(Setting::BattleMaidens, EventKind::WalkingTogether));
  CHECK_FALSE(turn::torn_in_fight(Setting::BattleMaidens, EventKind::HuntingTogether));
  CHECK_FALSE(turn::torn_in_fight(Setting::BattleMaidens, std::nullopt));
}

TEST_CASE("turn::shown_clothing_by_undress") {
  const TurnFacts half{.undress = Undress::Half};
  CHECK(half.shown_clothing("瑜伽服") == prompt::half_undressed("瑜伽服"));
  CHECK(half.shown_clothing("什么都没穿") == Text("什么都没穿"));
  CHECK(half.shown_clothing(std::nullopt) == prompt::half_undressed("衣服"));
  CHECK(half.shown_clothing(" ") == prompt::half_undressed("衣服"));
  // A line already half undone is not half undone again.
  CHECK(half.shown_clothing("瑜伽服，解开了一半") == Text("瑜伽服，解开了一半"));
  for (const TurnFacts& plain : {TurnFacts(), TurnFacts{.undress = Undress::Naked}}) {
    CHECK(plain.shown_clothing("瑜伽服") == Text("瑜伽服"));
    CHECK_FALSE(plain.shown_clothing(std::nullopt));
  }
}

TEST_CASE("turn::an_asked_outfit_with_fkk_is_shown_half_undressed_over_its_base") {
  TurnFacts f{.asked = asked("女仆装"), .undress = Undress::Half};
  // `worn`, what the scene state and the picture row keep, is the outfit alone.
  CHECK(f.worn(plan(), "黑白女仆装") == by("黑白女仆装", BY_STEWARD));
  CHECK(f.reply_outfit(plan(), "旧衣服") == prompt::half_undressed("女仆装"));
  f.engine_clothing = "Bandeau bikini";
  CHECK(f.worn(plan(), std::nullopt) == by("Bandeau bikini", BY_ENGINE));
  CHECK(f.reply_outfit(plan(), "旧衣服") == prompt::half_undressed("Bandeau bikini"));
  f = {.asked = asked(std::nullopt), .undress = Undress::Half};
  CHECK(f.reply_outfit(plan("白衬衫"), std::nullopt) == prompt::half_undressed("白衬衫"));
  // No base at all: over 「衣服」, and the old outfit is not carried.
  CHECK(f.reply_outfit(plan(), "旧衣服") == prompt::half_undressed("衣服"));
}

TEST_CASE("turn::an_accessory_layers_over_the_stored_outfit") {
  TurnFacts f = with(stored("女仆装", "steward", std::nullopt, 600), Accessory::Necklace);
  CHECK_FALSE(f.needs_steward(plan()));
  CHECK(f.dressed(plan("毛衣"), "衬衫") == by("女仆装，戴着项链", BY_STEWARD));
  const auto base = f.accessory_base();
  CHECK(must(base).clothing == "女仆装");
  CHECK(must(base).minutes == 10);

  f = with(stored("比基尼", "engine", "swimsuit", 600), Accessory::Lipstick);
  CHECK(f.dressed(plan(), std::nullopt) == by("比基尼，涂着口红", BY_ENGINE));
  const auto swimsuit = f.accessory_base();
  CHECK(must(swimsuit).wear == Text("swimsuit"));
  CHECK(f.reply_outfit(plan(), std::nullopt) == Text("比基尼，涂着口红"));

  // Derived: the plan's outfit stays the plan's, an unknown source reads as the engine's.
  f = with(stored("毛衣", "plan", std::nullopt, 600), Accessory::Necklace);
  CHECK(f.dressed(plan(), std::nullopt) == by("毛衣，戴着项链", BY_PLAN));
  f = with(stored("毛衣", std::nullopt, std::nullopt, 600), Accessory::Necklace);
  CHECK(f.dressed(plan(), std::nullopt) == by("毛衣，戴着项链", BY_ENGINE));
}

TEST_CASE("turn::the_engines_clothing_is_the_accessory_base") {
  TurnFacts f = with(stored("女仆装", "steward", std::nullopt, 600), Accessory::Necklace);
  f.engine_clothing = "什么都没穿";
  CHECK_FALSE(f.accessory_base());
  CHECK(f.dressed(plan(), std::nullopt) == by("什么都没穿，戴着项链", BY_ENGINE));
}

TEST_CASE("turn::a_second_accessory_is_appended_once") {
  TurnFacts f = with(stored("女仆装，戴着项链", "steward", std::nullopt, 600), Accessory::Necklace);
  CHECK(f.dressed(plan(), std::nullopt) == by("女仆装，戴着项链", BY_STEWARD));
  f.accessory = Accessory::Earrings;
  CHECK(f.dressed(plan(), std::nullopt) == by("女仆装，戴着项链，戴着耳环", BY_STEWARD));
}

TEST_CASE("turn::an_old_or_blank_outfit_is_no_base") {
  for (const TurnFacts& bare : {
           stored("女仆装", "steward", std::nullopt, 2760),
           stored("  ", "steward", std::nullopt, 60),
           TurnFacts(),
       }) {
    const TurnFacts f = with(bare, Accessory::Necklace);
    CHECK_FALSE(f.accessory_base());
    CHECK(f.needs_steward(plan()));
    CHECK(f.dressed(plan("毛衣"), std::nullopt) == by("毛衣，戴着项链", BY_PLAN));
    CHECK(f.dressed(plan(), "衬衫") == by("衬衫，戴着项链", BY_STEWARD));
    CHECK_FALSE(f.dressed(plan(), std::nullopt));
  }
  // Without an accessory there is no base and no phrase.
  const TurnFacts f = stored("女仆装", "steward", std::nullopt, 600);
  CHECK_FALSE(f.accessory_base());
  CHECK(f.needs_steward(plan()));
  CHECK(f.dressed(plan("毛衣"), std::nullopt) == by("毛衣", BY_PLAN));
}

TEST_CASE("turn::the_picture_state_says_what_she_changed") {
  const auto state = [](Accessory accessory) {
    return with(TurnFacts(), accessory).picture_state();
  };
  CHECK(with(TurnFacts{.doing = "在看书"}, Accessory::Necklace).picture_state() ==
        Text("在看书；刚戴上对方想看的项链，正在给对方看"));
  CHECK(state(Accessory::Lipstick) == Text("刚涂上对方想看的口红，正在给对方看"));
  CHECK(state(Accessory::Shoes) == Text("刚穿上对方想看的鞋子，正在给对方看"));
  CHECK(state(Accessory::Socks) == Text("刚穿上对方想看的袜子，正在给对方看"));
  CHECK(state(Accessory::Stockings) == Text("刚穿上对方想看的丝袜，正在给对方看"));
  CHECK(state(Accessory::Hat) == Text("刚戴上对方想看的帽子，正在给对方看"));
  CHECK(state(Accessory::TattooSticker) == Text("刚贴上对方想看的纹身贴纸，正在给对方看"));

  TurnFacts f{.asked = asked("女仆装")};
  CHECK(f.picture_state() == Text("刚换上对方想看的这一身，正在给对方看"));
  f.doing = "短途旅游；在坐火车";
  CHECK(f.picture_state() == Text("短途旅游；在坐火车；刚换上对方想看的这一身，正在给对方看"));

  CHECK(TurnFacts{.doing = "在坐火车"}.picture_state() == Text("在坐火车"));
  CHECK_FALSE(TurnFacts().picture_state());
}

TEST_CASE("turn::the_picture_scene_and_place") {
  CHECK(TurnFacts{.asked = asked("女仆装")}.picture_scene("上一轮的事").empty());
  CHECK(with(TurnFacts(), Accessory::Mask).picture_scene("场景") == "场景");
  CHECK(TurnFacts().picture_scene("上一轮的事") == "上一轮的事");

  // On a turn that starts a together event the reply keeps the place, the picture reads none.
  TurnFacts f{.event_lines = {.last_scene = "在地铁上"}};
  CHECK(f.picture_last_scene() == Text("在地铁上"));
  f.starts_event = true;
  CHECK_FALSE(f.picture_last_scene());
  CHECK(f.event_lines.last_scene == Text("在地铁上"));
}

TEST_CASE("turn::the_window_includes_its_edge") {
  CHECK(turn::within_window(2700));
  CHECK_FALSE(turn::within_window((45 * 60) + 1));
}

TEST_CASE("turn::the_carried_outfit_needs_wear_or_the_steward") {
  CHECK(stored("毛衣", "steward", std::nullopt, 600).carried_outfit(true) == Text("毛衣"));
  CHECK_FALSE(stored("毛衣", "steward", std::nullopt, 600).carried_outfit(false));
  CHECK(stored("女仆装", "engine", "maid", 600).carried_outfit(false) == Text("女仆装"));
  CHECK_FALSE(stored("刚把衣服脱了", "plan", std::nullopt, 600).carried_outfit(true));
  CHECK_FALSE(stored("", std::nullopt, "favorite", 600).carried_outfit(true));
  CHECK_FALSE(stored("毛衣", "steward", std::nullopt, (45 * 60) + 1).carried_outfit(true));
  CHECK_FALSE(TurnFacts().carried_outfit(true));
}

TEST_CASE("turn::the_steward_reads_the_last_outfit_whoever_dressed_her") {
  const auto worn = stored("刚把衣服脱了", "plan", std::nullopt, 125).last_worn();
  CHECK(must(worn).clothing == "刚把衣服脱了");
  CHECK(must(worn).minutes == 2);
  CHECK_FALSE(stored("毛衣", "steward", std::nullopt, (45 * 60) + 1).last_worn());
  CHECK_FALSE(TurnFacts().last_worn());
}

TEST_CASE("turn::the_place_is_carried_inside_the_window") {
  const auto at = [](std::int64_t seconds) {
    TurnFacts out;
    out.before.place = StoredPlace{.place = "在地铁上", .seconds_ago = seconds};
    return out;
  };
  CHECK(at(2700).carried_place() == Text("在地铁上"));
  CHECK_FALSE(at(259'200).carried_place());
  CHECK_FALSE(TurnFacts().carried_place());
}
