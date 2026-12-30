// SPDX-License-Identifier: MIT
// Upstream's `prompt.rs`, the texts of a user action.
#include "prompt/action.hpp"

#include "prompt/prompt.hpp"

#include "eros/core/text.hpp"
#include "eros/core/types.hpp"

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace eros::server::prompt {

namespace {

using core::UserAction;
using core::WearStyle;

std::optional<std::string_view> as_deref(const std::optional<std::string>& s) {
  return s ? std::optional<std::string_view>{*s} : std::nullopt;
}

// The words of the dance a dance action names; nullopt without a style.
std::optional<std::string> dance(const auto& a) {
  if (!a.style) {
    return std::nullopt;
  }
  return core::dance_words(*a.style, as_deref(a.name));
}

// `action_phrase`, one overload per action: those with fields, then the others in upstream's order.
struct Phrase {
  std::string operator()(const UserAction::Give& a) const {
    return "递给你 " + given_phrase(a.item, as_deref(a.name), a.quantity);
  }
  std::string operator()(const UserAction::AskDancing& a) const {
    const auto words = dance(a);
    return words ? "想看你跳" + *words : "想看你跳支舞";
  }
  std::string operator()(const UserAction::AskWear& a) const {
    if (!a.style) {
      return "想让你换身衣服";
    }
    if (*a.style == WearStyle::Topless) {
      return "想让你把上身的衣服脱了";
    }
    if (*a.style == WearStyle::Leaf) {
      return "想让你只用几片树叶遮住身体";
    }
    // A `custom` without a name reads as an ask without a style.
    const auto words = core::wear_words(*a.style, as_deref(a.name));
    return words ? "想让你换上" + *words : "想让你换身衣服";
  }
  std::string operator()(const UserAction::AskWearAccessory& a) const {
    return std::format("想让你{}{}", core::verb(a.accessory), core::zh(a.accessory));
  }
  // Asked without protection, the phrase says so.
  std::string operator()(const UserAction::SexTogether& a) const {
    if (!a.protection) {
      return a.name ? std::format("想和你上床，不戴套：「{}」", *a.name) : "想和你上床，不戴套";
    }
    return a.name ? std::format("想和你上床：「{}」", *a.name) : "想和你上床";
  }
  std::string operator()(const UserAction::DanceTogether& a) const {
    const auto words = dance(a);
    return words ? "想和你一起跳" + *words : "想和你一起跳舞";
  }
  std::string operator()(const UserAction::DanceNakedTogether& a) const {
    const auto words = dance(a);
    return words ? "想和你一起裸着跳" + *words : "想和你一起裸舞";
  }
  std::string operator()(const UserAction::CustomTogether& a) const {
    return "想和你一起：" + a.text;
  }
  std::string operator()(const UserAction::Custom& a) const { return a.text; }
  std::string operator()(const UserAction::Tip& a) const {
    return "给你发了一个红包，相当于" + std::string{tip_value_noun(a.amount_usd)};
  }
  std::string operator()(const UserAction::Gift& a) const {
    return std::format("送你「{}」", a.name);
  }
  std::string operator()(const UserAction::Date& a) const {
    return std::format("邀请你去约会（{}，{}）", a.place, a.content);
  }
  std::string operator()(const UserAction::Kiss& /*unused*/) const { return "凑过来想亲你"; }
  std::string operator()(const UserAction::Hug& /*unused*/) const { return "想抱你"; }
  std::string operator()(const UserAction::Touch& /*unused*/) const { return "伸手想摸你"; }
  std::string operator()(const UserAction::Lick& /*unused*/) const { return "想舔你"; }
  std::string operator()(const UserAction::FrenchKiss& /*unused*/) const {
    return "凑过来想和你舌吻";
  }
  std::string operator()(const UserAction::HugFromBehind& /*unused*/) const {
    return "悄悄走到你身后，想抱住你";
  }
  std::string operator()(const UserAction::Tease& /*unused*/) const { return "伸手想挑逗你"; }
  std::string operator()(const UserAction::Pat& /*unused*/) const { return "伸手想拍拍你"; }
  std::string operator()(const UserAction::Wink& /*unused*/) const { return "冲你抛了个媚眼"; }
  std::string operator()(const UserAction::Blink& /*unused*/) const { return "冲你眨巴眨巴眼睛"; }
  std::string operator()(const UserAction::AskMassage& /*unused*/) const {
    return "想让你帮忙按摩";
  }
  std::string operator()(const UserAction::Photo& /*unused*/) const {
    return "举起手机想给你拍张照";
  }
  std::string operator()(const UserAction::Bluff& /*unused*/) const {
    return "在你面前虚张声势，想唬住你";
  }
  std::string operator()(const UserAction::Threaten& /*unused*/) const { return "威胁你"; }
  std::string operator()(const UserAction::Trick& /*unused*/) const { return "想捉弄你"; }
  std::string operator()(const UserAction::Strip& /*unused*/) const { return "伸手想脱你的衣服"; }
  std::string operator()(const UserAction::AskStrip& /*unused*/) const {
    return "想让你把衣服脱了";
  }
  std::string operator()(const UserAction::ShowerTogether& /*unused*/) const {
    return "想和你一起淋浴";
  }
  std::string operator()(const UserAction::BathTogether& /*unused*/) const {
    return "想和你一起泡澡";
  }
  std::string operator()(const UserAction::SaunaTogether& /*unused*/) const {
    return "想和你一起蒸桑拿";
  }
  std::string operator()(const UserAction::ToiletTogether& /*unused*/) const {
    return "想和你一起去上厕所";
  }
  std::string operator()(const UserAction::SmokeTogether& /*unused*/) const {
    return "想和你一起去抽根烟";
  }
  std::string operator()(const UserAction::FallAsleepTogether& /*unused*/) const {
    return "想和你一起睡觉";
  }
  std::string operator()(const UserAction::WalkTogether& /*unused*/) const {
    return "想和你一起散步";
  }
  std::string operator()(const UserAction::SmokeWeedTogether& /*unused*/) const {
    return "想和你一起抽大麻";
  }
  std::string operator()(const UserAction::JogTogether& /*unused*/) const {
    return "想和你一起慢跑";
  }
  std::string operator()(const UserAction::YogaTogether& /*unused*/) const {
    return "想和你一起做瑜伽";
  }
  std::string operator()(const UserAction::StargazeTogether& /*unused*/) const {
    return "想和你一起看星星";
  }
  std::string operator()(const UserAction::RideHorseTogether& /*unused*/) const {
    return "想和你一起骑马";
  }
  std::string operator()(const UserAction::StreakTogether& /*unused*/) const {
    return "想和你一起裸奔";
  }
  std::string operator()(const UserAction::DrinkTogether& /*unused*/) const {
    return "想和你一起喝酒";
  }
  std::string operator()(const UserAction::Propose& /*unused*/) const { return "向你求婚"; }
  std::string operator()(const UserAction::BreakUp& /*unused*/) const { return "向你提出分手"; }
  std::string operator()(const UserAction::HotSpringTogether& /*unused*/) const {
    return "想和你一起泡温泉";
  }
  std::string operator()(const UserAction::FightTogether& /*unused*/) const {
    return "想和你一起去战斗";
  }
  std::string operator()(const UserAction::WorkoutTogether& /*unused*/) const {
    return "想和你一起健身";
  }
  std::string operator()(const UserAction::SwimTogether& /*unused*/) const {
    return "想和你一起游泳";
  }
  std::string operator()(const UserAction::ScubaDiveTogether& /*unused*/) const {
    return "想和你一起水肺潜水";
  }
  std::string operator()(const UserAction::SurfTogether& /*unused*/) const {
    return "想和你一起冲浪";
  }
  std::string operator()(const UserAction::WindsurfTogether& /*unused*/) const {
    return "想和你一起玩帆板";
  }
  std::string operator()(const UserAction::CycleTogether& /*unused*/) const {
    return "想和你一起骑单车";
  }
  std::string operator()(const UserAction::HikeTogether& /*unused*/) const {
    return "想和你一起爬山";
  }
  std::string operator()(const UserAction::SkiTogether& /*unused*/) const {
    return "想和你一起滑雪";
  }
  std::string operator()(const UserAction::AdventureTogether& /*unused*/) const {
    return "想和你一起去冒险";
  }
  std::string operator()(const UserAction::PlayWithFireTogether& /*unused*/) const {
    return "想和你一起玩火";
  }
  std::string operator()(const UserAction::SingTogether& /*unused*/) const {
    return "想和你一起唱歌";
  }
  std::string operator()(const UserAction::SkinnyDipTogether& /*unused*/) const {
    return "想和你一起裸泳";
  }
  std::string operator()(const UserAction::FreeDiveTogether& /*unused*/) const {
    return "想和你一起裸体自由潜水";
  }
  std::string operator()(const UserAction::SurfNakedTogether& /*unused*/) const {
    return "想和你一起裸体冲浪";
  }
  std::string operator()(const UserAction::CommitCrimeTogether& /*unused*/) const {
    return "想和你一起去犯罪";
  }
  std::string operator()(const UserAction::FishTogether& /*unused*/) const {
    return "想和你一起钓鱼";
  }
  std::string operator()(const UserAction::RideHorseNakedTogether& /*unused*/) const {
    return "想和你一起裸体骑马";
  }
  std::string operator()(const UserAction::YogaNakedTogether& /*unused*/) const {
    return "想和你一起裸体做瑜伽";
  }
  std::string operator()(const UserAction::HikeNakedTogether& /*unused*/) const {
    return "想和你一起裸体爬山";
  }
  std::string operator()(const UserAction::SkiNakedTogether& /*unused*/) const {
    return "想和你一起裸体滑雪";
  }
  std::string operator()(const UserAction::HotSpringNakedTogether& /*unused*/) const {
    return "想和你一起裸体泡温泉";
  }
  std::string operator()(const UserAction::MassageTogether& /*unused*/) const {
    return "想给你按摩";
  }
  std::string operator()(const UserAction::MassageNakedTogether& /*unused*/) const {
    return "想和你脱了衣服互相按摩";
  }
  std::string operator()(const UserAction::DiscoTogether& /*unused*/) const {
    return "想和你一起去蹦迪";
  }
  std::string operator()(const UserAction::RockClimbTogether& /*unused*/) const {
    return "想和你一起攀岩";
  }
  std::string operator()(const UserAction::MushroomTogether& /*unused*/) const {
    return "想和你一起吃迷幻蘑菇";
  }
  std::string operator()(const UserAction::SunbatheTogether& /*unused*/) const {
    return "想和你一起晒日光浴";
  }
  std::string operator()(const UserAction::ViewHouseTogether& /*unused*/) const {
    return "想和你一起去看房";
  }
  std::string operator()(const UserAction::HotpotTogether& /*unused*/) const {
    return "想和你一起吃火锅";
  }
  std::string operator()(const UserAction::HighSpeedRailTogether& /*unused*/) const {
    return "想和你一起坐高铁";
  }
  std::string operator()(const UserAction::TreatMeal& /*unused*/) const { return "想请你吃饭"; }
  std::string operator()(const UserAction::TreatMilkTea& /*unused*/) const {
    return "想请你喝奶茶";
  }
  std::string operator()(const UserAction::AskTreatMeal& /*unused*/) const {
    return "想让你请客吃饭";
  }
  std::string operator()(const UserAction::AskTreatMilkTea& /*unused*/) const {
    return "想让你请客喝奶茶";
  }
  std::string operator()(const UserAction::CookTogether& /*unused*/) const {
    return "想和你一起下厨";
  }
  std::string operator()(const UserAction::SparTogether& /*unused*/) const { return "想和你切磋"; }
  std::string operator()(const UserAction::QuarrelTogether& /*unused*/) const {
    return "想和你吵架";
  }
  std::string operator()(const UserAction::BuyCarTogether& /*unused*/) const {
    return "想和你一起买车";
  }
  std::string operator()(const UserAction::CampTogether& /*unused*/) const {
    return "想和你一起露营";
  }
  std::string operator()(const UserAction::BbqTogether& /*unused*/) const {
    return "想和你一起烧烤";
  }
  std::string operator()(const UserAction::HuntTogether& /*unused*/) const {
    return "想和你一起打猎";
  }
  std::string operator()(const UserAction::FarmTogether& /*unused*/) const {
    return "想和你一起种田";
  }
  std::string operator()(const UserAction::CatchFishTogether& /*unused*/) const {
    return "想和你一起捕鱼";
  }
  std::string operator()(const UserAction::CatchFishNakedTogether& /*unused*/) const {
    return "想和你一起裸身捕鱼";
  }
  std::string operator()(const UserAction::SeafoodTogether& /*unused*/) const {
    return "想和你一起吃海鲜";
  }
  std::string operator()(const UserAction::Challenge& /*unused*/) const { return "向你发起挑战"; }
  std::string operator()(const UserAction::Bet& /*unused*/) const { return "想和你打个赌"; }
  std::string operator()(const UserAction::PlayMahjong& /*unused*/) const { return "想和你打麻将"; }
  std::string operator()(const UserAction::PlayPoker& /*unused*/) const { return "想和你打扑克"; }
  std::string operator()(const UserAction::ChallengeCooking& /*unused*/) const {
    return "向你发起厨艺挑战";
  }
};

// The action as a sentence about the user, without an undress.
std::string plain_subject(const UserAction& a) {
  if (const auto* custom = std::get_if<UserAction::Custom>(&a.value)) {
    return std::format("对方的动作：「{}」", custom->text);
  }
  if (const auto* custom = std::get_if<UserAction::CustomTogether>(&a.value)) {
    return std::format("对方想和你一起做一件事：「{}」", custom->text);
  }
  if (const auto* tip = std::get_if<UserAction::Tip>(&a.value)) {
    return std::format("对方{}，对你来说算「{}」的一笔", action_phrase(a),
                       tip_tier_adjective(tip->amount_usd));
  }
  if (const auto* date = std::get_if<UserAction::Date>(&a.value)) {
    return std::format("对方邀请你去约会：地点「{}」，安排「{}」，大约 {} 小时", date->place,
                       date->content, core::hours(date->duration));
  }
  return "对方" + action_phrase(a);
}

// A stored row's action and how far the `fkk` stored beside it undresses a pair
// `romance_compatible` or not.
std::pair<std::optional<UserAction>, std::optional<core::Undress>>
action_and_undress(const core::Value* meta, bool romance_compatible) {
  std::optional<UserAction> action = action_from_metadata(meta);
  std::optional<core::Undress> undress;
  if (action) {
    // An action was read, so `meta` is an object with an `action`.
    const bool fkk = core::stored_fkk(meta->at("action"));
    undress = core::fkk_undress(*action, fkk, romance_compatible);
  }
  return {std::move(action), undress};
}

} // namespace

std::string_view tip_tier_adjective(double amount_usd) {
  if (amount_usd < 10.0) {
    return "一般";
  }
  if (amount_usd < 100.0) {
    return "有点多";
  }
  if (amount_usd < 1'000.0) {
    return "超级多";
  }
  if (amount_usd < 10'000.0) {
    return "非常夸张";
  }
  return "近乎不可思议";
}

std::string_view tip_value_noun(double amount_usd) {
  if (amount_usd < 10.0) {
    return "一杯饮料";
  }
  if (amount_usd < 100.0) {
    return "一个汉堡";
  }
  if (amount_usd < 1'000.0) {
    return "一块手表";
  }
  if (amount_usd < 10'000.0) {
    return "一部新手机";
  }
  if (amount_usd < 100'000.0) {
    return "一辆车";
  }
  if (amount_usd < 10'000'000.0) {
    return "一套房子";
  }
  return "一个国家";
}

std::string action_phrase(const UserAction& a) { return std::visit(Phrase{}, a.value); }

std::string action_subject(const UserAction& a, std::optional<core::Undress> undress) {
  return plain_subject(a) + std::string{fkk_suffix(undress)};
}

std::string asked_action(const UserAction& a, std::optional<core::Undress> undress) {
  return plain_subject(a) + std::string{fkk_asked(undress)};
}

std::string action_marker(const UserAction& a, std::optional<core::Undress> undress) {
  return std::format("（{}{}）", action_phrase(a), fkk_suffix(undress));
}

std::string stored_user_text(const core::Value* meta, std::string_view text,
                             bool romance_compatible) {
  const auto [action, undress] = action_and_undress(meta, romance_compatible);
  return user_text_with_action(action ? &*action : nullptr, undress, text);
}

std::string transcript_user_text(const core::Value* meta, std::string_view text,
                                 bool romance_compatible) {
  const auto [action, undress] = action_and_undress(meta, romance_compatible);
  return user_text_with_action(action ? &*action : nullptr, picture_undress(undress), text);
}

std::string user_text_with_action(const UserAction* action, std::optional<core::Undress> undress,
                                  std::string_view text) {
  if (action == nullptr) {
    return std::string{text};
  }
  return action_marker(*action, undress) + std::string{text};
}

std::string user_action_context(const UserAction& a, std::optional<core::Undress> undress,
                                core::ActionResponse response,
                                std::optional<std::string_view> tip_personality) {
  const std::string_view personality = core::trim(tip_personality.value_or(""));
  const bool in_character =
      std::holds_alternative<UserAction::Tip>(a.value) && !personality.empty();
  const std::string closing =
      in_character ? std::format("代入你「{}」的打赏人格，用你自己的话回应。", personality)
                   : "用你自己的话回应。";
  return "\n"
         "\n"
         "[user_action]\n" +
         action_outcome(a, undress, response) + closing;
}

std::optional<Outcomes> social_outcomes(const UserAction& a) {
  if (std::holds_alternative<UserAction::Bluff>(a.value)) {
    return Outcomes{"你信了", "你没信"};
  }
  if (std::holds_alternative<UserAction::Threaten>(a.value)) {
    return Outcomes{"你被吓到了", "你没吃这一套"};
  }
  if (std::holds_alternative<UserAction::Trick>(a.value)) {
    return Outcomes{"你上当了", "你识破了"};
  }
  if (std::holds_alternative<UserAction::Challenge>(a.value) ||
      std::holds_alternative<UserAction::ChallengeCooking>(a.value)) {
    return Outcomes{"你应战了", "你没应战"};
  }
  if (std::holds_alternative<UserAction::Bet>(a.value)) {
    return Outcomes{"你答应打这个赌", "你没答应"};
  }
  if (std::holds_alternative<UserAction::PlayMahjong>(a.value)) {
    return Outcomes{"你答应打麻将", "你没答应"};
  }
  if (std::holds_alternative<UserAction::PlayPoker>(a.value)) {
    return Outcomes{"你答应打扑克", "你没答应"};
  }
  if (std::holds_alternative<UserAction::BreakUp>(a.value)) {
    return Outcomes{"你同意分手", "你不同意分手"};
  }
  return std::nullopt;
}

std::string action_outcome(const UserAction& a, std::optional<core::Undress> undress,
                           core::ActionResponse response) {
  const auto [yes, no] = social_outcomes(a).value_or(Outcomes{"你接受了", "你没有接受"});
  return std::format("{}，{}。", action_subject(a, undress),
                     response == core::ActionResponse::Accept ? yes : no);
}

std::string composer_user_text(const UserAction* action, std::optional<core::Undress> undress,
                               std::optional<core::ActionResponse> response,
                               std::string_view text) {
  const std::optional<core::Undress> shown = picture_undress(undress);
  std::string out = user_text_with_action(action, shown, text);
  if (action != nullptr && response) {
    out += "\n" + action_outcome(*action, shown, *response);
  }
  return out;
}

} // namespace eros::server::prompt
