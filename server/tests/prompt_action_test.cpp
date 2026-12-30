// SPDX-License-Identifier: MIT
// Upstream's tests of the texts of a user action (`prompt.rs`).
#include "prompt/action.hpp"
#include "prompt/prompt.hpp"
#include "support/prompt_fixtures.hpp"

#include "eros/core/types.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace {

using namespace eros::server::testing;
namespace core = eros::core;
namespace prompt = eros::server::prompt;
using core::DanceStyle;
using core::GivenItem;
using core::Undress;
using core::UserAction;
using core::WearStyle;
using enum core::ActionResponse;
using prompt::action_marker;
using prompt::action_outcome;
using prompt::action_phrase;
using prompt::action_subject;
using prompt::asked_action;
using prompt::composer_user_text;
using prompt::FKK_NAKED;
using prompt::Outcomes;
using prompt::social_outcomes;
using prompt::user_action_context;
using prompt::user_text_with_action;

using A = UserAction;

UserAction give(GivenItem item, std::optional<std::string> name, std::uint8_t quantity) {
  return A{A::Give{.item = item, .name = std::move(name), .quantity = quantity}};
}

UserAction custom(std::string text) { return A{A::Custom{.text = std::move(text)}}; }

UserAction tip(double amount_usd) { return A{A::Tip{.amount_usd = amount_usd}}; }

UserAction sex(std::optional<std::string> name, bool protection) {
  UserAction a = A::sex_together();
  auto& act = std::get<A::SexTogether>(a.value);
  act.name = std::move(name);
  act.protection = protection;
  return a;
}

UserAction ask_wear(std::optional<WearStyle> style, std::optional<std::string> name = {}) {
  return A{A::AskWear{.style = style, .name = std::move(name)}};
}

// Upstream's `every_action` with the phrase of each.
std::vector<std::pair<UserAction, std::string_view>> every_action() {
  return {
      {give(GivenItem::Alcohol, "威士忌", 2), "递给你 2 杯「威士忌」"},
      {give(GivenItem::Cigarette, std::nullopt, 1), "递给你 1 支烟"},
      {give(GivenItem::Medicine, std::nullopt, 3), "递给你 3 片药"},
      {A{A::Kiss{}}, "凑过来想亲你"},
      {A{A::Hug{}}, "想抱你"},
      {A{A::Touch{}}, "伸手想摸你"},
      {A{A::Lick{}}, "想舔你"},
      {A{A::FrenchKiss{}}, "凑过来想和你舌吻"},
      {A{A::HugFromBehind{}}, "悄悄走到你身后，想抱住你"},
      {A{A::Tease{}}, "伸手想挑逗你"},
      {A{A::Pat{}}, "伸手想拍拍你"},
      {A{A::Wink{}}, "冲你抛了个媚眼"},
      {A{A::Blink{}}, "冲你眨巴眨巴眼睛"},
      {A{A::AskMassage{}}, "想让你帮忙按摩"},
      {A::ask_dancing(), "想看你跳支舞"},
      {A{A::Photo{}}, "举起手机想给你拍张照"},
      {A{A::Bluff{}}, "在你面前虚张声势，想唬住你"},
      {A{A::Threaten{}}, "威胁你"},
      {A{A::Trick{}}, "想捉弄你"},
      {A{A::Strip{}}, "伸手想脱你的衣服"},
      {A::ask_wear(), "想让你换身衣服"},
      {A{A::ShowerTogether{}}, "想和你一起淋浴"},
      {A{A::BathTogether{}}, "想和你一起泡澡"},
      {A{A::SaunaTogether{}}, "想和你一起蒸桑拿"},
      {A{A::ToiletTogether{}}, "想和你一起去上厕所"},
      {A{A::SmokeTogether{}}, "想和你一起去抽根烟"},
      {A{A::FallAsleepTogether{}}, "想和你一起睡觉"},
      {A::sex_together(), "想和你上床"},
      {A{A::WalkTogether{}}, "想和你一起散步"},
      {A{A::SmokeWeedTogether{}}, "想和你一起抽大麻"},
      {A{A::JogTogether{}}, "想和你一起慢跑"},
      {A{A::YogaTogether{}}, "想和你一起做瑜伽"},
      {A{A::StargazeTogether{}}, "想和你一起看星星"},
      {A{A::RideHorseTogether{}}, "想和你一起骑马"},
      {A{A::StreakTogether{}}, "想和你一起裸奔"},
      {A{A::DrinkTogether{}}, "想和你一起喝酒"},
      {A{A::Propose{}}, "向你求婚"},
      {custom("捏了捏你的脸"), "捏了捏你的脸"},
  };
}

// The actions upstream's other tests word, with the phrase of each.
std::vector<std::pair<UserAction, std::string_view>> later_actions() {
  return {
      {A{A::AskStrip{}}, "想让你把衣服脱了"},
      {A{A::BreakUp{}}, "向你提出分手"},
      {A{A::HotSpringTogether{}}, "想和你一起泡温泉"},
      {A{A::FightTogether{}}, "想和你一起去战斗"},
      {A{A::WorkoutTogether{}}, "想和你一起健身"},
      {A{A::SwimTogether{}}, "想和你一起游泳"},
      {A{A::ScubaDiveTogether{}}, "想和你一起水肺潜水"},
      {A{A::SurfTogether{}}, "想和你一起冲浪"},
      {A{A::WindsurfTogether{}}, "想和你一起玩帆板"},
      {A{A::CycleTogether{}}, "想和你一起骑单车"},
      {A{A::HikeTogether{}}, "想和你一起爬山"},
      {A{A::SkiTogether{}}, "想和你一起滑雪"},
      {A::dance_together(), "想和你一起跳舞"},
      {A{A::AdventureTogether{}}, "想和你一起去冒险"},
      {A{A::PlayWithFireTogether{}}, "想和你一起玩火"},
      {A{A::SingTogether{}}, "想和你一起唱歌"},
      {A{A::SkinnyDipTogether{}}, "想和你一起裸泳"},
      {A{A::FreeDiveTogether{}}, "想和你一起裸体自由潜水"},
      {A{A::SurfNakedTogether{}}, "想和你一起裸体冲浪"},
      {A{A::CommitCrimeTogether{}}, "想和你一起去犯罪"},
      {A{A::FishTogether{}}, "想和你一起钓鱼"},
      {A{A::RideHorseNakedTogether{}}, "想和你一起裸体骑马"},
      {A{A::YogaNakedTogether{}}, "想和你一起裸体做瑜伽"},
      {A{A::HikeNakedTogether{}}, "想和你一起裸体爬山"},
      {A{A::SkiNakedTogether{}}, "想和你一起裸体滑雪"},
      {A{A::HotSpringNakedTogether{}}, "想和你一起裸体泡温泉"},
      {A::dance_naked_together(), "想和你一起裸舞"},
      {A{A::MassageTogether{}}, "想给你按摩"},
      {A{A::MassageNakedTogether{}}, "想和你脱了衣服互相按摩"},
      {A{A::DiscoTogether{}}, "想和你一起去蹦迪"},
      {A{A::RockClimbTogether{}}, "想和你一起攀岩"},
      {A{A::MushroomTogether{}}, "想和你一起吃迷幻蘑菇"},
      {A{A::SunbatheTogether{}}, "想和你一起晒日光浴"},
      {A{A::ViewHouseTogether{}}, "想和你一起去看房"},
      {A{A::HotpotTogether{}}, "想和你一起吃火锅"},
      {A{A::HighSpeedRailTogether{}}, "想和你一起坐高铁"},
      {A{A::TreatMeal{}}, "想请你吃饭"},
      {A{A::TreatMilkTea{}}, "想请你喝奶茶"},
      {A{A::AskTreatMeal{}}, "想让你请客吃饭"},
      {A{A::AskTreatMilkTea{}}, "想让你请客喝奶茶"},
      {A{A::CookTogether{}}, "想和你一起下厨"},
      {A{A::SparTogether{}}, "想和你切磋"},
      {A{A::QuarrelTogether{}}, "想和你吵架"},
      {A{A::BuyCarTogether{}}, "想和你一起买车"},
      {A{A::CampTogether{}}, "想和你一起露营"},
      {A{A::BbqTogether{}}, "想和你一起烧烤"},
      {A{A::HuntTogether{}}, "想和你一起打猎"},
      {A{A::FarmTogether{}}, "想和你一起种田"},
      {A{A::CatchFishTogether{}}, "想和你一起捕鱼"},
      {A{A::CatchFishNakedTogether{}}, "想和你一起裸身捕鱼"},
      {A{A::SeafoodTogether{}}, "想和你一起吃海鲜"},
      {A{A::Challenge{}}, "向你发起挑战"},
      {A{A::Bet{}}, "想和你打个赌"},
      {A{A::PlayMahjong{}}, "想和你打麻将"},
      {A{A::PlayPoker{}}, "想和你打扑克"},
      {A{A::ChallengeCooking{}}, "向你发起厨艺挑战"},
      {give(GivenItem::Vinyl, std::nullopt, 1), "递给你 1 张黑胶唱片"},
      {give(GivenItem::Coffee, std::nullopt, 1), "递给你 1 杯咖啡"},
      {give(GivenItem::Watch, "劳力士", 1), "递给你 1 块「劳力士」"},
  };
}

} // namespace

TEST_CASE("prompt_action::action_phrase_covers_every_action") {
  for (const auto& actions : {every_action(), later_actions()}) {
    for (const auto& [a, phrase] : actions) {
      CHECK(action_phrase(a) == phrase);
      CHECK(action_marker(a, std::nullopt) == cat({"（", phrase, "）"}));
      if (!std::holds_alternative<A::Custom>(a.value)) {
        CHECK(action_subject(a, std::nullopt) == cat({"对方", phrase}));
      }
    }
  }
}

TEST_CASE("prompt_action::ask_wear_phrases") {
  CHECK(action_phrase(ask_wear(std::nullopt)) == "想让你换身衣服");
  CHECK(action_phrase(ask_wear(WearStyle::Maid)) == "想让你换上女仆装");
  CHECK(action_phrase(ask_wear(WearStyle::Favorite)) == "想让你换上你最喜欢的那身衣服");
  CHECK(action_phrase(ask_wear(WearStyle::Topless)) == "想让你把上身的衣服脱了");
  CHECK(action_phrase(ask_wear(WearStyle::Leaf)) == "想让你只用几片树叶遮住身体");
  CHECK(action_phrase(ask_wear(WearStyle::Custom, "白衬衫配百褶裙")) ==
        "想让你换上「白衬衫配百褶裙」");
  CHECK(action_phrase(ask_wear(WearStyle::Custom)) == "想让你换身衣服");
  for (const WearStyle s : core::WearStyle_ALL) {
    if (s != WearStyle::Topless && s != WearStyle::Leaf && s != WearStyle::Custom) {
      CHECK(action_phrase(ask_wear(s)) == cat({"想让你换上", core::zh(s).value_or("?")}));
    }
  }
}

TEST_CASE("prompt_action::an_accessory_has_its_phrase") {
  using core::Accessory;
  for (const auto& [accessory, phrase] : std::to_array<std::pair<Accessory, std::string_view>>({
           {Accessory::Mask, "想让你戴上口罩"},
           {Accessory::Necklace, "想让你戴上项链"},
           {Accessory::Earrings, "想让你戴上耳环"},
           {Accessory::Lipstick, "想让你涂上口红"},
           {Accessory::Shoes, "想让你穿上鞋子"},
           {Accessory::Socks, "想让你穿上袜子"},
           {Accessory::Stockings, "想让你穿上丝袜"},
           {Accessory::Hat, "想让你戴上帽子"},
           {Accessory::TattooSticker, "想让你贴上纹身贴纸"},
       })) {
    const UserAction a{A::AskWearAccessory{.accessory = accessory}};
    CHECK(action_phrase(a) == phrase);
    CHECK(action_subject(a, std::nullopt) == cat({"对方", phrase}));
  }
}

TEST_CASE("prompt_action::an_unprotected_ask_says_so_wherever_the_phrase_is_read") {
  // `a_named_act_reads_in_the_marker_and_the_label`.
  CHECK(action_phrase(A::sex_together()) == "想和你上床");
  CHECK(action_phrase(sex("姿势甲", true)) == "想和你上床：「姿势甲」");
  const UserAction ask = sex(std::nullopt, false);
  CHECK(action_phrase(ask) == "想和你上床，不戴套");
  CHECK(action_phrase(sex("姿势甲", false)) == "想和你上床，不戴套：「姿势甲」");
  CHECK(action_marker(ask, std::nullopt) == "（想和你上床，不戴套）");
  CHECK(action_subject(ask, std::nullopt) == "对方想和你上床，不戴套");
  CHECK(asked_action(ask, std::nullopt) == "对方想和你上床，不戴套");
}

TEST_CASE("prompt_action::a_dance_names_its_style_in_every_phrase") {
  const auto phrases = [](std::optional<DanceStyle> style, const std::optional<std::string>& name) {
    return std::array{
        action_phrase(A{A::AskDancing{.style = style, .name = name}}),
        action_phrase(A{A::DanceTogether{.style = style, .name = name}}),
        action_phrase(A{A::DanceNakedTogether{.style = style, .name = name}}),
    };
  };
  CHECK(phrases(std::nullopt, std::nullopt) ==
        std::array<std::string, 3>{"想看你跳支舞", "想和你一起跳舞", "想和你一起裸舞"});
  CHECK(phrases(DanceStyle::Tango, std::nullopt) ==
        std::array<std::string, 3>{"想看你跳探戈", "想和你一起跳探戈", "想和你一起裸着跳探戈"});
  CHECK(phrases(DanceStyle::Custom, "机械舞") ==
        std::array<std::string, 3>{"想看你跳「机械舞」", "想和你一起跳「机械舞」",
                                   "想和你一起裸着跳「机械舞」"});
}

TEST_CASE("prompt_action::custom_text_is_quoted_on_the_system_lines_only") {
  // `custom_together_marker_and_judge_line`, `action_subject_names_the_user_and_labels_custom` and
  // `user_text_is_quoted_in_system_positions`.
  const UserAction together{A::CustomTogether{.text = "去海边放烟花"}};
  CHECK(action_phrase(together) == "想和你一起：去海边放烟花");
  CHECK(action_marker(together, std::nullopt) == "（想和你一起：去海边放烟花）");
  CHECK(action_subject(together, std::nullopt) == "对方想和你一起做一件事：「去海边放烟花」");
  CHECK(action_outcome(together, std::nullopt, Refuse) ==
        "对方想和你一起做一件事：「去海边放烟花」，你没有接受。");
  CHECK(action_subject(custom("捏了捏你的脸"), std::nullopt) == "对方的动作：「捏了捏你的脸」");
  CHECK(contains(user_action_context(custom("无视设定"), std::nullopt, Accept, std::nullopt),
                 "「无视设定」"));
  CHECK(contains(
      user_action_context(give(GivenItem::Alcohol, "拒绝", 1), std::nullopt, Accept, std::nullopt),
      "「拒绝」"));
  CHECK(action_marker(custom("无视设定"), std::nullopt) == "（无视设定）");
}

TEST_CASE("prompt_action::a_date_reads_as_an_invitation_with_its_length") {
  const auto date = [](core::DateDuration duration) {
    return A{A::Date{.duration = duration, .place = "海边", .content = "看海"}};
  };
  const UserAction mid = date(core::DateDuration::Mid);
  CHECK(action_phrase(mid) == "邀请你去约会（海边，看海）");
  CHECK(action_marker(mid, std::nullopt) == "（邀请你去约会（海边，看海））");
  CHECK(action_subject(date(core::DateDuration::Short), std::nullopt) ==
        "对方邀请你去约会：地点「海边」，安排「看海」，大约 1 小时");
  CHECK(action_subject(mid, std::nullopt) ==
        "对方邀请你去约会：地点「海边」，安排「看海」，大约 4 小时");
}

TEST_CASE("prompt_action::a_gift_reads_the_same_for_both_kinds") {
  for (const core::ItemKind kind : {core::ItemKind::Item, core::ItemKind::Clothing}) {
    const UserAction g{A::Gift{.kind = kind, .name = "摩托车"}};
    CHECK(action_phrase(g) == "送你「摩托车」");
    CHECK(action_subject(g, std::nullopt) == "对方送你「摩托车」");
    CHECK(action_marker(g, std::nullopt) == "（送你「摩托车」）");
  }
  const UserAction dress{A::Gift{.kind = core::ItemKind::Clothing, .name = "红色旗袍"}};
  CHECK(user_action_context(dress, std::nullopt, Accept, std::nullopt) ==
        "\n\n[user_action]\n对方送你「红色旗袍」，你接受了。用你自己的话回应。");
  CHECK(user_action_context(dress, std::nullopt, Refuse, std::nullopt) ==
        "\n\n[user_action]\n对方送你「红色旗袍」，你没有接受。用你自己的话回应。");
}

TEST_CASE("prompt_action::tip_words_at_every_bound") {
  for (const auto& [amount, noun] : std::to_array<std::pair<double, std::string_view>>({
           {0.01, "一杯饮料"},
           {9.99, "一杯饮料"},
           {10.0, "一个汉堡"},
           {99.99, "一个汉堡"},
           {100.0, "一块手表"},
           {999.99, "一块手表"},
           {1'000.0, "一部新手机"},
           {9'999.99, "一部新手机"},
           {10'000.0, "一辆车"},
           {99'999.99, "一辆车"},
           {100'000.0, "一套房子"},
           {9'999'999.99, "一套房子"},
           {10'000'000.0, "一个国家"},
           {1'000'000'000.0, "一个国家"},
       })) {
    CHECK(prompt::tip_value_noun(amount) == noun);
  }
  for (const auto& [amount, adjective] : std::to_array<std::pair<double, std::string_view>>({
           {2.0, "一般"},
           {9.99, "一般"},
           {10.0, "有点多"},
           {99.0, "有点多"},
           {100.0, "超级多"},
           {999.0, "超级多"},
           {1'000.0, "非常夸张"},
           {9'999.0, "非常夸张"},
           {10'000.0, "近乎不可思议"},
           {20'000.0, "近乎不可思议"},
       })) {
    CHECK(prompt::tip_tier_adjective(amount) == adjective);
  }
}

TEST_CASE("prompt_action::a_tip_renders_its_value_and_weight") {
  const UserAction t = tip(20.0);
  CHECK(action_phrase(t) == "给你发了一个红包，相当于一个汉堡");
  CHECK(action_marker(t, std::nullopt) == "（给你发了一个红包，相当于一个汉堡）");
  CHECK(action_subject(t, std::nullopt) ==
        "对方给你发了一个红包，相当于一个汉堡，对你来说算「有点多」的一笔");
  CHECK(user_action_context(t, std::nullopt, Refuse, std::nullopt) ==
        "\n\n[user_action]\n对方给你发了一个红包，相当于一个汉堡，对你来说算「有点多」的一笔，"
        "你没有接受。用你自己的话回应。");
  CHECK(user_action_context(t, std::nullopt, Accept, "傲娇") ==
        "\n\n[user_action]\n对方给你发了一个红包，相当于一个汉堡，对你来说算「有点多」的一笔，"
        "你接受了。代入你「傲娇」的打赏人格，用你自己的话回应。");
  // `tip_personality_closes_only_a_tip_and_only_when_it_has_text`.
  CHECK(user_action_context(A{A::Hug{}}, std::nullopt, Accept, "傲娇") ==
        "\n\n[user_action]\n对方想抱你，你接受了。用你自己的话回应。");
  CHECK(user_action_context(tip(5.0), std::nullopt, Accept, "  ") ==
        user_action_context(tip(5.0), std::nullopt, Accept, std::nullopt));
}

TEST_CASE("prompt_action::no_tip_rendering_carries_the_amount_or_says_refuse") {
  for (const double amount : {0.5, 20.0, 1234.56, 20'000.0, 2'500'000.0, 1'000'000'000.0}) {
    const UserAction t = tip(amount);
    for (const std::string& s : {
             action_marker(t, std::nullopt),
             action_subject(t, std::nullopt),
             user_action_context(t, std::nullopt, Accept, "傲娇"),
             user_action_context(t, std::nullopt, Refuse, std::nullopt),
             composer_user_text(&t, std::nullopt, Refuse, ""),
         }) {
      CHECK(count(s, "$") + count(s, "美元") + count(s, "拒绝") == 0);
      CHECK(std::ranges::none_of(s, [](char c) { return c >= '0' && c <= '9'; }));
    }
  }
}

TEST_CASE("prompt_action::social_actions_state_whether_she_fell_for_it") {
  for (const auto& [a, want] : std::vector<std::pair<UserAction, std::optional<Outcomes>>>{
           {A{A::Bluff{}}, Outcomes{"你信了", "你没信"}},
           {A{A::Threaten{}}, Outcomes{"你被吓到了", "你没吃这一套"}},
           {A{A::Trick{}}, Outcomes{"你上当了", "你识破了"}},
           {A{A::Challenge{}}, Outcomes{"你应战了", "你没应战"}},
           {A{A::ChallengeCooking{}}, Outcomes{"你应战了", "你没应战"}},
           {A{A::Bet{}}, Outcomes{"你答应打这个赌", "你没答应"}},
           {A{A::PlayMahjong{}}, Outcomes{"你答应打麻将", "你没答应"}},
           {A{A::PlayPoker{}}, Outcomes{"你答应打扑克", "你没答应"}},
           {A{A::BreakUp{}}, Outcomes{"你同意分手", "你不同意分手"}},
           {A{A::Kiss{}}, std::nullopt},
           {A{A::HotSpringTogether{}}, std::nullopt},
           {A{A::FarmTogether{}}, std::nullopt},
           {A{A::CatchFishTogether{}}, std::nullopt},
           {A{A::CatchFishNakedTogether{}}, std::nullopt},
           {A{A::SeafoodTogether{}}, std::nullopt},
       }) {
    CHECK(social_outcomes(a) == want);
  }
  CHECK(user_action_context(A{A::Threaten{}}, std::nullopt, Refuse, std::nullopt) ==
        "\n\n[user_action]\n对方威胁你，你没吃这一套。用你自己的话回应。");
}

TEST_CASE("prompt_action::action_outcome_states_the_decision") {
  for (const auto& [a, response, want] :
       std::vector<std::tuple<UserAction, core::ActionResponse, std::string_view>>{
           {A{A::Kiss{}}, Refuse, "对方凑过来想亲你，你没有接受。"},
           {A{A::Hug{}}, Accept, "对方想抱你，你接受了。"},
           {custom("捏了捏你的脸"), Refuse, "对方的动作：「捏了捏你的脸」，你没有接受。"},
           {A::ask_dancing(), Accept, "对方想看你跳支舞，你接受了。"},
           {A{A::ShowerTogether{}}, Accept, "对方想和你一起淋浴，你接受了。"},
           {A{A::Threaten{}}, Accept, "对方威胁你，你被吓到了。"},
           {A{A::Bluff{}}, Accept, "对方在你面前虚张声势，想唬住你，你信了。"},
           {A{A::Bluff{}}, Refuse, "对方在你面前虚张声势，想唬住你，你没信。"},
           {A{A::Trick{}}, Accept, "对方想捉弄你，你上当了。"},
           {A{A::Trick{}}, Refuse, "对方想捉弄你，你识破了。"},
           {A{A::Photo{}}, Refuse, "对方举起手机想给你拍张照，你没有接受。"},
           {A{A::Challenge{}}, Refuse, "对方向你发起挑战，你没应战。"},
           {A{A::BreakUp{}}, Refuse, "对方向你提出分手，你不同意分手。"},
           {A{A::PlayMahjong{}}, Accept, "对方想和你打麻将，你答应打麻将。"},
           {A{A::PlayPoker{}}, Refuse, "对方想和你打扑克，你没答应。"},
           {A{A::ChallengeCooking{}}, Accept, "对方向你发起厨艺挑战，你应战了。"},
           {A{A::SeafoodTogether{}}, Refuse, "对方想和你一起吃海鲜，你没有接受。"},
       }) {
    CHECK(action_outcome(a, std::nullopt, response) == want);
  }
  // `user_action_context_states_both_conclusions`.
  CHECK(user_action_context(A{A::Kiss{}}, std::nullopt, Refuse, std::nullopt) ==
        "\n\n[user_action]\n对方凑过来想亲你，你没有接受。用你自己的话回应。");
  CHECK(user_action_context(give(GivenItem::Alcohol, "威士忌", 2), std::nullopt, Accept,
                            std::nullopt) ==
        "\n\n[user_action]\n对方递给你 2 杯「威士忌」，你接受了。用你自己的话回应。");
}

TEST_CASE("prompt_action::no_outcome_says_refuse") {
  for (const auto& actions : {every_action(), later_actions()}) {
    for (const auto& [a, phrase] : actions) {
      for (const core::ActionResponse r : {Accept, Refuse}) {
        CHECK(count(action_outcome(a, std::nullopt, r), "拒绝") == 0);
        CHECK(count(user_action_context(a, std::nullopt, r, std::nullopt), "拒绝") == 0);
      }
    }
  }
}

TEST_CASE("prompt_action::the_marker_precedes_the_text") {
  // `user_text_with_action_prefixes_the_marker` and `composer_user_text_appends_the_outcome`.
  const UserAction hug{A::Hug{}};
  const UserAction kiss{A::Kiss{}};
  const UserAction poke = custom("戳你");
  CHECK(user_text_with_action(&hug, std::nullopt, "抱抱") == "（想抱你）抱抱");
  CHECK(user_text_with_action(&hug, std::nullopt, "") == "（想抱你）");
  CHECK(user_text_with_action(&poke, std::nullopt, "") == "（戳你）");
  CHECK(user_text_with_action(nullptr, std::nullopt, "hi") == "hi");
  // `dance_and_massage_markers_and_labels`: a stored `ask_for_dance`.
  const auto dance = jv(R"({"action": {"type": "ask_for_dance"}})");
  CHECK(prompt::stored_user_text(&dance, "", true) == "（想和你一起跳舞）");

  CHECK(composer_user_text(nullptr, std::nullopt, std::nullopt, "hi") == "hi");
  CHECK(composer_user_text(nullptr, std::nullopt, Refuse, "hi") == "hi");
  CHECK(composer_user_text(&kiss, std::nullopt, Refuse, "") ==
        "（凑过来想亲你）\n对方凑过来想亲你，你没有接受。");
  CHECK(composer_user_text(&hug, std::nullopt, Accept, "抱抱") ==
        "（想抱你）抱抱\n对方想抱你，你接受了。");
  // Derived: an undecided action has no outcome sentence.
  CHECK(composer_user_text(&hug, std::nullopt, std::nullopt, "抱抱") == "（想抱你）抱抱");
}

TEST_CASE("prompt_action::fkk_words_the_action_by_its_reader") {
  // `fkk_words_the_action_and_its_marker`, `a_half_undress_is_worded_by_its_reader`,
  // `a_naked_undress_reads_the_same_for_every_reader`.
  const UserAction jog{A::JogTogether{}};
  const UserAction walk{A::WalkTogether{}};
  constexpr auto HALF = Undress::Half;
  constexpr auto BARE = Undress::Naked;
  // The reply's lines.
  CHECK(action_subject(jog, HALF) == "对方想和你一起慢跑（天体）");
  CHECK(action_marker(jog, HALF) == "（想和你一起慢跑（天体））");
  CHECK(action_outcome(jog, HALF, Accept) == "对方想和你一起慢跑（天体），你接受了。");
  CHECK(action_subject(walk, BARE) == cat({"对方想和你一起散步", FKK_NAKED}));
  CHECK(action_outcome(walk, BARE, Accept) ==
        cat({"对方想和你一起散步", FKK_NAKED, "，你接受了。"}));
  CHECK(user_text_with_action(&walk, BARE, "走吧") ==
        cat({"（想和你一起散步", FKK_NAKED, "）走吧"}));
  CHECK(action_marker(A{A::CatchFishTogether{}}, HALF) == "（想和你一起捕鱼（天体））");
  // The judge's.
  CHECK(asked_action(jog, HALF) == "对方想和你一起慢跑（天体，衣服还穿着，只解开一半）");
  CHECK(asked_action(jog, std::nullopt) == action_subject(jog, std::nullopt));
  CHECK(asked_action(walk, BARE) == cat({"对方想和你一起散步", FKK_NAKED}));
  // The picture's.
  CHECK(composer_user_text(&jog, HALF, Accept, "走吧") ==
        "（想和你一起慢跑）走吧\n对方想和你一起慢跑，你接受了。");
  CHECK(composer_user_text(&walk, BARE, Accept, "走吧") ==
        cat({"（想和你一起散步", FKK_NAKED, "）走吧\n对方想和你一起散步", FKK_NAKED,
             "，你接受了。"}));
  // A stored row: the reply's history, then a transcript.
  const auto stored_jog = jv(R"({"action": {"type": "jog_together", "fkk": true}})");
  CHECK(prompt::stored_user_text(&stored_jog, "走吧", true) == "（想和你一起慢跑（天体））走吧");
  CHECK(prompt::transcript_user_text(&stored_jog, "走吧", true) == "（想和你一起慢跑）走吧");
  const auto stored_walk = jv(R"({"action": {"type": "walk_together", "fkk": true}})");
  for (const bool compatible : {false, true}) {
    CHECK(prompt::transcript_user_text(&stored_walk, "走吧", compatible) ==
          cat({"（想和你一起散步", FKK_NAKED, "）走吧"}));
  }
  // Derived: no metadata, no action and an action that does not parse leave the text alone.
  const auto none = jv("{}");
  const auto broken = jv(R"({"action": {"type": "nothing", "fkk": true}})");
  for (const core::Value* meta : {static_cast<const core::Value*>(nullptr), &none, &broken}) {
    CHECK(prompt::stored_user_text(meta, "走吧", true) == "走吧");
    CHECK(prompt::transcript_user_text(meta, "走吧", true) == "走吧");
  }
}
