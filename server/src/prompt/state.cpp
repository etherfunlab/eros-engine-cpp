// SPDX-License-Identifier: MIT
// Upstream's `prompt.rs`, the texts of her state a turn renders: lingering gives, needs, events,
// reactions and the engine's clothing lines.
#include "prompt/prompt.hpp"

#include "eros/core/text.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::prompt {

namespace {

using core::CompanionPersona;
using core::EventKind;
using store::repo::activity::ActivityRecord;
using store::repo::events::CurrentEvents;
using store::repo::events::EventRecord;

// A separation that ended while the user wrote into its silence; also the standard offline text
// for the kind.
constexpr std::string_view SEPARATION_UNREAD =
    "你们之前说好分开一阵，现在时间到了；对方那时发来的消息你现在才看到";

// A separation that ended with the user honouring it.
constexpr std::string_view SEPARATION_HONOURED =
    "你们之前说好分开一阵，现在时间到了，你们重新开始联系";

// How much of a message a reaction quotes.
constexpr std::size_t REACTION_QUOTE_CHARS = 20;

std::string join(const std::vector<std::string>& items, std::string_view separator) {
  std::string out;
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (i > 0) {
      out += separator;
    }
    out += items[i];
  }
  return out;
}

// `split_whitespace().collect::<Vec<_>>().join(" ")`.
std::string collapse_whitespace(std::string_view s) {
  std::string out;
  bool pending_space = false;
  for (std::size_t pos = 0; pos < s.size();) {
    const std::size_t at = pos;
    if (core::is_whitespace(core::next_char(s, pos))) {
      pending_space = !out.empty();
      continue;
    }
    if (pending_space) {
      out += ' ';
      pending_space = false;
    }
    out += s.substr(at, pos - at);
  }
  return out;
}

// [`doing_label`] without an undress.
std::string plain_label(EventKind kind, std::optional<std::string_view> text) {
  if (text) {
    switch (kind) {
    case EventKind::CustomTogether:
      return "和对方一起：「" + std::string{*text} + "」";
    case EventKind::HavingSexTogether:
      return "和对方上床：「" + std::string{*text} + "」";
    case EventKind::DancingTogether:
      return "和对方一起跳" + std::string{*text};
    case EventKind::NakedDancingTogether:
      return "和对方一起裸着跳" + std::string{*text};
    default:
      break;
    }
  }
  return std::string{event_label(kind)};
}

// [`doing_label`] as the judge's `[近期事件]` reads it, with the judge's suffix.
std::string asked_label(EventKind kind, std::optional<std::string_view> text,
                        std::optional<core::Undress> undress) {
  return plain_label(kind, text) + std::string{fkk_asked(undress)};
}

// What `c` holds in `slot`: the event, its text and the user's `fkk` on it.
struct Stored {
  core::PastEvent event;
  std::optional<std::string_view> text;
  bool fkk;
};

std::optional<Stored> stored_in(const CurrentEvents& c, core::Slot slot) {
  const auto of = [](const EventRecord& e) {
    return Stored{
        .event = e.past(),
        .text = e.text ? std::optional<std::string_view>{*e.text} : std::nullopt,
        .fkk = e.fkk,
    };
  };
  switch (slot) {
  case core::Slot::Background:
    return c.background ? std::optional{of(*c.background)} : std::nullopt;
  case core::Slot::Cycle:
    if (!c.cycle) {
      return std::nullopt;
    }
    return Stored{
        .event =
            {
                .kind = c.cycle->kind,
                .started_at = c.cycle->started_at,
                .ends_at = c.cycle->ends_at,
            },
        .text = std::nullopt,
        .fkk = false,
    };
  case core::Slot::Foreground:
    return c.foreground ? std::optional{of(*c.foreground)} : std::nullopt;
  }
  return std::nullopt;
}

// The slots in the order they are rendered: the background, her cycle, then the foreground.
constexpr std::array<core::Slot, 3> RENDER_ORDER = {
    core::Slot::Background,
    core::Slot::Cycle,
    core::Slot::Foreground,
};

// The standard unexplained entry, unless the separation entry speaks for the same event.
const EventRecord* standard_entry(const EventRecord* offline,
                                  const std::pair<EventRecord, bool>* separation) {
  if (offline == nullptr || (separation != nullptr && separation->first.id == offline->id)) {
    return nullptr;
  }
  return offline;
}

} // namespace

std::string given_phrase(core::GivenItem item, std::optional<std::string_view> name,
                         std::uint8_t quantity) {
  const auto [unit, word] = [item] -> std::pair<std::string_view, std::string_view> {
    switch (item) {
    case core::GivenItem::Cigarette:
      return {"支", "烟"};
    case core::GivenItem::Alcohol:
      return {"杯", "酒"};
    case core::GivenItem::Medicine:
      return {"片", "药"};
    case core::GivenItem::Food:
      return {"份", "吃的"};
    case core::GivenItem::SoftDrink:
      return {"瓶", "饮料"};
    case core::GivenItem::Tea:
      return {"杯", "茶"};
    case core::GivenItem::Coffee:
      return {"杯", "咖啡"};
    case core::GivenItem::Herb:
      return {"包", "药草"};
    case core::GivenItem::Cuisine:
      return {"道", "菜"};
    case core::GivenItem::Dessert:
      return {"份", "甜点"};
    case core::GivenItem::Soup:
      return {"碗", "汤"};
    case core::GivenItem::IceTreat:
      return {"份", "冰品"};
    case core::GivenItem::MilkTea:
      return {"杯", "奶茶"};
    case core::GivenItem::Watch:
      return {"块", "手表"};
    case core::GivenItem::Gem:
      return {"颗", "宝石"};
    case core::GivenItem::Gold:
      return {"块", "黄金"};
    case core::GivenItem::Camera:
      return {"台", "相机"};
    case core::GivenItem::Cash:
      return {"张", "钞票"};
    case core::GivenItem::Antique:
      return {"件", "古董"};
    case core::GivenItem::Artwork:
      return {"件", "艺术品"};
    case core::GivenItem::Handmade:
      return {"份", "手作礼物"};
    case core::GivenItem::CreditCard:
      return {"张", "信用卡"};
    case core::GivenItem::Flower:
      return {"朵", "花"};
    case core::GivenItem::Jewelry:
      return {"件", "首饰"};
    case core::GivenItem::Car:
      return {"辆", "汽车"};
    case core::GivenItem::Motorcycle:
      return {"辆", "摩托车"};
    case core::GivenItem::Boat:
      return {"艘", "船"};
    case core::GivenItem::Horse:
      return {"匹", "马"};
    case core::GivenItem::Bicycle:
      return {"辆", "单车"};
    case core::GivenItem::SportsCar:
      return {"辆", "跑车"};
    case core::GivenItem::OffRoadVehicle:
      return {"辆", "越野车"};
    case core::GivenItem::Truck:
      return {"辆", "货车"};
    case core::GivenItem::Necklace:
      return {"条", "项链"};
    case core::GivenItem::Handbag:
      return {"个", "皮包"};
    case core::GivenItem::Book:
      return {"本", "书"};
    case core::GivenItem::Knife:
      return {"把", "防身的刀"};
    case core::GivenItem::Gun:
      return {"把", "防身的枪"};
    case core::GivenItem::Instrument:
      return {"件", "乐器"};
    case core::GivenItem::Cassette:
      return {"盒", "录音带"};
    case core::GivenItem::Cd:
      return {"张", "CD"};
    case core::GivenItem::Vinyl:
      return {"张", "黑胶唱片"};
    case core::GivenItem::Shoes:
      return {"双", "鞋"};
    }
    throw std::logic_error("unknown given item");
  }();
  if (name) {
    return std::format("{} {}「{}」", unsigned{quantity}, unit, *name);
  }
  return std::format("{} {}{}", unsigned{quantity}, unit, word);
}

std::string_view effect_word(core::GivenItem item, std::uint8_t level) {
  using W = std::array<std::string_view, 4>;
  constexpr W CIGARETTE = {"余味还在", "还有点飘", "烟劲很足", "抽得头晕"};
  constexpr W ALCOHOL = {"有一点酒意", "微醺", "醉意上头", "醉得厉害"};
  constexpr W MEDICINE = {"药效轻微", "药效明显", "药效很强", "药劲过猛"};
  constexpr W FOOD = {"还留着点饱", "挺饱的", "刚吃饱", "吃撑了"};
  constexpr W SOFT_DRINK = {"嘴里还有点甜", "挺解渴", "正爽口", "喝得肚子发胀"};
  constexpr W TEA = {"茶香还在", "心静了些", "神清气爽", "喝得有点心慌"};
  constexpr W COFFEE = {"提了点神", "精神起来了", "精神很足", "心跳得有点快"};
  constexpr W HERB = {"药草劲还轻", "药草见效了", "药草劲很足", "药草劲太冲"};
  constexpr W CUISINE = {"回味还在", "吃得挺满足", "吃得正香", "吃撑了"};
  constexpr W DESSERT = {"嘴里还留着甜", "吃得挺开心", "甜得正满足", "甜得发腻"};
  constexpr W SOUP = {"胃里还暖着", "喝得挺舒服", "浑身暖和", "喝得肚子发胀"};
  constexpr W ICE_TREAT = {"嘴里还凉丝丝的", "吃得挺凉快", "凉得正舒服", "冰得头疼"};
  constexpr W MILK_TEA = {"嘴里还留着奶香", "喝得挺满足", "甜得正舒服", "喝得发腻"};
  const W* words = nullptr;
  switch (item) {
  case core::GivenItem::Cigarette:
    words = &CIGARETTE;
    break;
  case core::GivenItem::Alcohol:
    words = &ALCOHOL;
    break;
  case core::GivenItem::Medicine:
    words = &MEDICINE;
    break;
  case core::GivenItem::Food:
    words = &FOOD;
    break;
  case core::GivenItem::SoftDrink:
    words = &SOFT_DRINK;
    break;
  case core::GivenItem::Tea:
    words = &TEA;
    break;
  case core::GivenItem::Coffee:
    words = &COFFEE;
    break;
  case core::GivenItem::Herb:
    words = &HERB;
    break;
  case core::GivenItem::Cuisine:
    words = &CUISINE;
    break;
  case core::GivenItem::Dessert:
    words = &DESSERT;
    break;
  case core::GivenItem::Soup:
    words = &SOUP;
    break;
  case core::GivenItem::IceTreat:
    words = &ICE_TREAT;
    break;
  case core::GivenItem::MilkTea:
    words = &MILK_TEA;
    break;
  default:
    // A valuable has an empty curve, so no effect ever names one.
    return "";
  }
  return words->at(static_cast<std::size_t>(std::clamp<std::uint8_t>(level, 1, 4)) - 1);
}

std::string_view effect_direction(core::EffectPhase phase) {
  switch (phase) {
  case core::EffectPhase::Rising:
    return "还在往上走";
  case core::EffectPhase::Peak:
    return "正在劲头上";
  case core::EffectPhase::Fading:
    return "在慢慢退";
  }
  throw std::logic_error("unknown effect phase");
}

std::optional<std::string> body_state(std::span<const core::ActiveEffect> effects) {
  if (effects.empty()) {
    return std::nullopt;
  }
  std::vector<std::string> parts;
  parts.reserve(effects.size());
  for (const core::ActiveEffect& e : effects) {
    const std::optional<std::string_view> name =
        e.name ? std::optional<std::string_view>{*e.name} : std::nullopt;
    parts.push_back(std::format("{}，{}，{}", given_phrase(e.item, name, e.quantity),
                                effect_word(e.item, e.level), effect_direction(e.phase)));
  }
  return join(parts, "；");
}

std::optional<std::string> needs_line(const core::Needs& n, const core::Habits& habits,
                                      double pick) {
  std::vector<std::string_view> uses;
  for (const auto& [set, words] : std::to_array<std::pair<std::optional<bool>, std::string_view>>({
           {habits.smoking, "很想抽根烟"},
           {habits.alcoholic, "很想喝一杯"},
           {habits.drug, "很想抽口大麻"},
           {habits.coffee, "很想喝杯咖啡"},
           {habits.gluttony, "很想吃顿好的"},
           {habits.sugar, "很想吃点甜的"},
           {habits.salty, "很想吃点咸的"},
           {habits.spicy, "很想吃点辣的"},
           {habits.hotpot, "很想吃顿火锅"},
           {habits.ice, "很想吃点冰的"},
           {habits.milk_tea, "很想喝杯奶茶"},
           {habits.cooking, "很想下厨做顿饭"},
       })) {
    if (set == true) {
      uses.push_back(words);
    }
  }
  std::string_view craving = "很想放纵一下";
  if (!uses.empty()) {
    const auto i =
        static_cast<std::size_t>(std::clamp(pick, 0.0, 1.0) * static_cast<double>(uses.size()));
    craving = uses[std::min(i, uses.size() - 1)];
  }

  std::vector<std::string> words;
  const auto say = [&words](core::NeedLevel level, std::string_view low, std::string_view high) {
    if (level == core::NeedLevel::Low && !low.empty()) {
      words.emplace_back(low);
    } else if (level == core::NeedLevel::High) {
      words.emplace_back(high);
    }
  };
  say(n.social, "不想跟人打交道", "想找人说说话");
  say(n.emotional, "心里挺满足", "很想被在乎");
  say(n.outing, "只想待在屋里", "想出门走走");
  // A low `indulgence` says nothing.
  say(n.indulgence, "", craving);
  if (words.empty()) {
    return std::nullopt;
  }
  return join(words, "；");
}

std::optional<core::UserAction> action_from_metadata(const core::Value* meta) {
  if (meta == nullptr || !meta->is_object()) {
    return std::nullopt;
  }
  const auto action = meta->find("action");
  if (action == meta->end() || !action->is_object()) {
    return std::nullopt;
  }
  core::Value obj = *action;
  obj.erase("response");
  try {
    return core::Json(obj).get<core::UserAction>();
  } catch (const nlohmann::json::exception&) {
    return std::nullopt;
  }
}

std::optional<core::ActionResponse> action_response_from_metadata(const core::Value* meta) {
  if (meta == nullptr || !meta->is_object()) {
    return std::nullopt;
  }
  const auto action = meta->find("action");
  if (action == meta->end() || !action->is_object()) {
    return std::nullopt;
  }
  const auto response = action->find("response");
  if (response == action->end()) {
    return std::nullopt;
  }
  try {
    return core::Json(*response).get<core::ActionResponse>();
  } catch (const nlohmann::json::exception&) {
    return std::nullopt;
  }
}

std::vector<core::ActiveEffect>
effects_from_metadata(std::span<const std::optional<core::Value>> rows) {
  std::vector<std::optional<core::UserAction>> prior;
  prior.reserve(rows.size());
  for (const std::optional<core::Value>& m : rows) {
    const core::Value* meta = m ? &*m : nullptr;
    prior.push_back(action_response_from_metadata(meta) == core::ActionResponse::Accept
                        ? action_from_metadata(meta)
                        : std::nullopt);
  }
  return core::active_effects(prior);
}

std::string_view fkk_suffix(std::optional<core::Undress> undress) {
  if (!undress) {
    return "";
  }
  return *undress == core::Undress::Naked ? FKK_NAKED : FKK_HALF;
}

std::string_view fkk_asked(std::optional<core::Undress> undress) {
  return undress == core::Undress::Half ? FKK_HALF_ASKED : fkk_suffix(undress);
}

std::optional<core::Undress> picture_undress(std::optional<core::Undress> undress) {
  return undress == core::Undress::Naked ? undress : std::nullopt;
}

std::string_view event_label(EventKind kind) {
  using K = EventKind;
  switch (kind) {
  case K::PoliceEncounter:
    return "被警察拦下问话";
  case K::AnimalEncounter:
    return "路上遇到小动物";
  case K::HitStranger:
    return "打了路人";
  case K::HitSuperior:
    return "打了上级";
  case K::HitClient:
    return "打了客户";
  case K::SuddenDesire:
    return "突然很想要";
  case K::Showering:
    return "洗澡中";
  case K::Bathing:
    return "泡澡中";
  case K::OnTheWay:
    return "赶路中";
  case K::PeriodScare:
    return "月经没来";
  case K::PregnancyScare:
    return "验出怀孕";
  case K::GotBumped:
    return "被撞了";
  case K::WantQuarrel:
    return "想跟对方吵架";
  case K::WantQuarrelStranger:
    return "想跟路人吵架";
  case K::WantQuarrelSuperior:
    return "想跟上级吵架";
  case K::WantQuarrelClient:
    return "想跟客户吵架";
  case K::ScoldedByStranger:
    return "被路人骂了";
  case K::ScoldedBySuperior:
    return "被上级骂了";
  case K::ScoldedByClient:
    return "被客户骂了";
  case K::SawBag:
    return "看中了一个包";
  case K::SawClothes:
    return "看中了一件衣服";
  case K::AdmiringScenery:
    return "在看风景";
  case K::AdmiringArt:
    return "在看展";
  case K::TakingSelfie:
    return "刚拍了张自拍";
  case K::TempWork:
    return "临时接到工作";
  case K::ExMessage:
    return "前任发来消息";
  case K::GotHitByStranger:
    return "被路人打了";
  case K::GotHitBySuperior:
    return "被上级打了";
  case K::GotHitByClient:
    return "被客户打了";
  case K::Breakup:
    return "刚分手";
  case K::WorkingOut:
    return "在健身";
  case K::Reading:
    return "在看书";
  case K::Gaming:
    return "在打游戏";
  case K::AwayFromPhone:
    return "没看手机";
  case K::Unwell:
    return "不舒服";
  case K::Irritable:
    return "烦躁";
  case K::Busy:
    return "正在忙";
  case K::InBattle:
    return "在打一场硬仗";
  case K::Asleep:
    return "睡着了";
  case K::OutShopping:
    return "在逛街";
  case K::BrosGathering:
    return "兄弟聚会";
  case K::SisGathering:
    return "姐妹聚会";
  case K::OnTheRoad:
    return "在路上";
  case K::WatchingShow:
    return "在看表演";
  case K::HavingSex:
    return "在做爱";
  case K::WantToGoOut:
    return "想出门";
  case K::WantToGoHome:
    return "想回家";
  case K::Sick:
    return "生病中";
  case K::Period:
    return "月经中";
  case K::Hospitalized:
    return "住院";
  case K::PostSurgery:
    return "刚做完手术";
  case K::BusinessTrip:
    return "出差";
  case K::ShortTrip:
    return "短途旅游";
  case K::LongTrip:
    return "长途旅游";
  case K::HometownVisit:
    return "回老家";
  case K::TakingSpace:
    return "说好暂时分开";
  case K::FellOut:
    return "为分开的事闹得不愉快";
  case K::TakenAway:
    return "被带走了";
  case K::TravelingTogether:
    return "和对方一起旅行";
  case K::BathingTogether:
    return "和对方一起洗澡";
  case K::OnADate:
    return "和对方约会";
  case K::Strip:
    return "刚脱了衣服";
  case K::BirdEncounter:
    return "遇到一只鸟";
  case K::ExWantsBack:
    return "前任来求复合";
  case K::WantToQuitJob:
    return "想辞职";
  case K::PonderingLife:
    return "在思考人生";
  case K::Streaking:
    return "刚裸奔了一圈";
  case K::WantToSeeSea:
    return "想去看海";
  case K::WantHotSpring:
    return "想去泡温泉";
  case K::WantSauna:
    return "想去洗桑拿";
  case K::GotLost:
    return "迷路了";
  case K::Drinking:
    return "在喝酒";
  case K::Smoking:
    return "在抽烟";
  case K::SmokingWeed:
    return "在抽大麻";
  case K::JustHaveSex:
    return "刚做完爱";
  case K::Masturbating:
    return "自慰中";
  case K::MissedRide:
    return "没赶上车";
  case K::OnABoat:
    return "在船上";
  case K::OnACruise:
    return "在游轮上";
  case K::OnABus:
    return "在坐大巴";
  case K::OnATrain:
    return "在坐火车";
  case K::OnAPlane:
    return "在飞机上";
  case K::Driving:
    return "在开车";
  case K::OnATaxi:
    return "在出租车上";
  case K::OnACarriage:
    return "在马车上";
  case K::UsingToilet:
    return "上厕所中";
  case K::Raining:
    return "外面在下雨";
  case K::Thundering:
    return "外面在打雷";
  case K::DoingMakeup:
    return "在化妆";
  case K::ChangingClothes:
    return "在换衣服";
  case K::FlashOfInspiration:
    return "灵光一闪";
  case K::Creating:
    return "在创作";
  case K::WatchingTv:
    return "在看电视";
  case K::ListeningToRadio:
    return "在听广播";
  case K::ReadingNewspaper:
    return "在看报纸";
  case K::WantToPlayWater:
    return "想去玩水";
  case K::WantToSwim:
    return "想去游泳";
  case K::Snowing:
    return "外面在下雪";
  case K::ShoweringTogether:
    return "和对方一起淋浴";
  case K::SaunaTogether:
    return "和对方一起蒸桑拿";
  case K::UsingToiletTogether:
    return "和对方一起上厕所";
  case K::SmokingTogether:
    return "和对方一起抽烟";
  case K::AsleepTogether:
    return "和对方睡在一起";
  case K::HavingSexTogether:
    return "和对方上床";
  case K::WalkingTogether:
    return "和对方一起散步";
  case K::SmokingWeedTogether:
    return "和对方一起抽大麻";
  case K::JoggingTogether:
    return "和对方一起慢跑";
  case K::YogaTogether:
    return "和对方一起做瑜伽";
  case K::StargazingTogether:
    return "和对方一起看星星";
  case K::HorseRidingTogether:
    return "和对方一起骑马";
  case K::StreakingTogether:
    return "和对方一起裸奔";
  case K::DrinkingTogether:
    return "和对方一起喝酒";
  case K::HotSpringTogether:
    return "和对方一起泡温泉";
  case K::FightingTogether:
    return "和对方并肩作战";
  case K::WorkingOutTogether:
    return "和对方一起健身";
  case K::SwimmingTogether:
    return "和对方一起游泳";
  case K::ScubaDivingTogether:
    return "和对方一起水肺潜水";
  case K::SurfingTogether:
    return "和对方一起冲浪";
  case K::WindsurfingTogether:
    return "和对方一起玩帆板";
  case K::CyclingTogether:
    return "和对方一起骑单车";
  case K::HikingTogether:
    return "和对方一起爬山";
  case K::SkiingTogether:
    return "和对方一起滑雪";
  case K::DancingTogether:
    return "和对方一起跳舞";
  case K::AdventuringTogether:
    return "和对方一起冒险";
  case K::PlayingWithFireTogether:
    return "和对方一起玩火";
  case K::SingingTogether:
    return "和对方一起唱歌";
  case K::SkinnyDippingTogether:
    return "和对方一起裸泳";
  case K::FreeDivingTogether:
    return "和对方一起裸体自由潜水";
  case K::NakedSurfingTogether:
    return "和对方一起裸体冲浪";
  case K::CommittingCrimeTogether:
    return "和对方一起犯罪";
  case K::FishingTogether:
    return "和对方一起钓鱼";
  case K::NakedHorseRidingTogether:
    return "和对方一起裸体骑马";
  case K::NakedYogaTogether:
    return "和对方一起裸体做瑜伽";
  case K::NakedHikingTogether:
    return "和对方一起裸体爬山";
  case K::NakedSkiingTogether:
    return "和对方一起裸体滑雪";
  case K::NakedHotSpringTogether:
    return "和对方一起裸体泡温泉";
  case K::NakedDancingTogether:
    return "和对方一起裸舞";
  case K::MassagingTogether:
    return "让对方给自己按摩";
  case K::NakedMassagingTogether:
    return "和对方脱了衣服互相按摩";
  case K::DiscoTogether:
    return "和对方一起蹦迪";
  case K::RockClimbingTogether:
    return "和对方一起攀岩";
  case K::EatingMushroomsTogether:
    return "和对方一起吃迷幻蘑菇";
  case K::SunbathingTogether:
    return "和对方一起晒日光浴";
  case K::HouseViewingTogether:
    return "和对方一起看房";
  case K::EatingHotpotTogether:
    return "和对方一起吃火锅";
  case K::EatingTogether:
    return "和对方一起吃饭";
  case K::DrinkingMilkTeaTogether:
    return "和对方一起喝奶茶";
  case K::CookingTogether:
    return "和对方一起下厨";
  case K::FormalDinnerTogether:
    return "和对方一起吃正式大餐";
  case K::SparringTogether:
    return "和对方切磋";
  case K::QuarrelingTogether:
    return "和对方吵架";
  case K::CarBuyingTogether:
    return "和对方一起买车";
  case K::CampingTogether:
    return "和对方一起露营";
  case K::BarbecuingTogether:
    return "和对方一起烧烤";
  case K::HuntingTogether:
    return "和对方一起打猎";
  case K::FarmingTogether:
    return "和对方一起种田";
  case K::CatchingFishTogether:
    return "和对方一起捕鱼";
  case K::NakedCatchingFishTogether:
    return "和对方一起裸身捕鱼";
  case K::EatingSeafoodTogether:
    return "和对方一起吃海鲜";
  case K::OnHighSpeedRailTogether:
    return "和对方一起坐高铁";
  case K::CustomTogether:
    return "和对方一起做一件事";
  }
  throw std::logic_error("unknown event kind");
}

std::string doing_label(EventKind kind, std::optional<std::string_view> text,
                        std::optional<core::Undress> undress) {
  return plain_label(kind, text) + std::string{fkk_suffix(undress)};
}

std::optional<std::string> current_state(std::optional<EventKind> background,
                                         std::optional<EventKind> cycle,
                                         std::optional<Doing> foreground) {
  std::vector<std::string> labels;
  for (const std::optional<Doing>& d : {
           background ? std::optional{Doing{.kind = *background}} : std::nullopt,
           cycle ? std::optional{Doing{.kind = *cycle}} : std::nullopt,
           foreground,
       }) {
    if (d) {
      labels.push_back(doing_label(d->kind, d->text, picture_undress(d->undress)));
    }
  }
  if (labels.empty()) {
    return std::nullopt;
  }
  return join(labels, "；");
}

std::string span_text(core::Duration d) {
  const std::int64_t mins = d.num_minutes();
  if (mins < 60) {
    return "不到 1 小时";
  }
  if (mins < std::int64_t{48} * 60) {
    return std::format("{} 小时",
                       static_cast<std::int64_t>(std::round(static_cast<double>(mins) / 60.0)));
  }
  return std::format(
      "{} 天", static_cast<std::int64_t>(std::round(static_cast<double>(mins) / (24.0 * 60.0))));
}

std::string ends_text(core::Duration ends_in) {
  const std::string span = span_text(ends_in);
  if (ends_in.num_minutes() < 60) {
    return span + "后结束";
  }
  return "约 " + span + "后结束";
}

std::string event_when_text(core::Timestamp started_at, core::Timestamp ends_at,
                            core::Timestamp now) {
  const std::string started = span_text(now - started_at);
  if (ends_at > now) {
    return std::format("{}前开始，{}", started, ends_text(ends_at - now));
  }
  const core::Duration lasted = ends_at - started_at;
  if (lasted.num_minutes() < 60) {
    return std::format("{}前开始，持续不到 1 小时", started);
  }
  return std::format("{}前开始，持续 {}", started, span_text(lasted));
}

std::optional<std::string> events_judge_text(const CurrentEvents& c, const EventRecord* offline,
                                             const std::pair<EventRecord, bool>* separation,
                                             const EventRecord* scare,
                                             const ActivityRecord* date_back,
                                             bool romance_compatible) {
  std::vector<std::string> items;
  for (const core::Slot slot : RENDER_ORDER) {
    const auto stored = stored_in(c, slot);
    if (!stored) {
      continue;
    }
    const core::PastEvent& e = stored->event;
    const auto undress = core::undressed_by_fkk(e.kind, stored->fkk, romance_compatible);
    if (core::is_false_alarm(e.kind)) {
      items.push_back(asked_label(e.kind, stored->text, undress));
      continue;
    }
    items.push_back(std::format("{}（{}前开始，{}）", asked_label(e.kind, stored->text, undress),
                                span_text(c.at - e.started_at), ends_text(e.ends_at - c.at)));
  }
  const auto text_of = [](const EventRecord& e) {
    return e.text ? std::optional<std::string_view>{*e.text} : std::nullopt;
  };
  if (const EventRecord* a = standard_entry(offline, separation); a != nullptr) {
    items.push_back(std::format("{}（{}前结束，期间对方的消息你没有回）",
                                doing_label(a->kind, text_of(*a), std::nullopt),
                                span_text(c.at - a->ends_at)));
  }
  if (separation != nullptr) {
    const auto& [e, wrote] = *separation;
    const std::string_view tail = wrote ? "期间对方的消息你没有回" : "对方等到了约定之后";
    items.push_back(std::format("{}（{}前结束，{}）", doing_label(e.kind, text_of(e), std::nullopt),
                                span_text(c.at - e.ends_at), tail));
  }
  if (scare != nullptr) {
    items.push_back(std::format("{}（{}前结束，结果是虚惊一场）",
                                doing_label(scare->kind, text_of(*scare), std::nullopt),
                                span_text(c.at - scare->ends_at)));
  }
  if (date_back != nullptr && date_back->ends_at) {
    items.push_back(std::format("{}（{}前结束）", event_label(EventKind::OnADate),
                                span_text(c.at - *date_back->ends_at)));
  }
  if (items.empty()) {
    return std::nullopt;
  }
  return join(items, "；");
}

std::optional<std::string> events_reply_text(const CurrentEvents& c, bool romance_compatible,
                                             std::optional<std::string_view> music_taste) {
  return events_reply_text_starting(c, std::nullopt, romance_compatible, music_taste);
}

std::optional<std::string> events_reply_text_starting(const CurrentEvents& c,
                                                      std::optional<Doing> starting,
                                                      bool romance_compatible,
                                                      std::optional<std::string_view> music_taste) {
  const auto music = [music_taste](EventKind kind) {
    if (music_taste && (kind == EventKind::SingingTogether || kind == EventKind::DiscoTogether)) {
      return "；你的音乐品味：" + std::string{*music_taste};
    }
    return std::string{};
  };
  std::vector<std::string> items;
  for (const core::Slot slot : RENDER_ORDER) {
    if (starting && core::slot(starting->kind) == slot) {
      items.push_back(std::format("{}（刚开始{}）",
                                  doing_label(starting->kind, starting->text, starting->undress),
                                  music(starting->kind)));
      continue;
    }
    const auto stored = stored_in(c, slot);
    if (!stored) {
      continue;
    }
    const core::PastEvent& e = stored->event;
    const auto undress = core::undressed_by_fkk(e.kind, stored->fkk, romance_compatible);
    if (core::is_false_alarm(e.kind)) {
      items.push_back(doing_label(e.kind, stored->text, undress));
    } else {
      items.push_back(std::format("{}（{}{}）", doing_label(e.kind, stored->text, undress),
                                  ends_text(e.ends_at - c.at), music(e.kind)));
    }
  }
  if (items.empty()) {
    return std::nullopt;
  }
  return join(items, "；");
}

std::string date_line(std::string_view place, std::string_view content) {
  return std::format("地点「{}」；安排「{}」", place, content);
}

std::optional<std::string_view> aftermath_text(EventKind kind) {
  switch (kind) {
  case EventKind::AwayFromPhone:
    return "有段时间没看手机，对方那时发来的消息你现在才看到";
  case EventKind::Busy:
    return "一直在忙，对方那时发来的消息你现在才看到";
  case EventKind::InBattle:
    return "在打一场硬仗，对方那时发来的消息你现在才看到";
  case EventKind::Asleep:
    return "睡着了，对方那时发来的消息你现在才看到";
  case EventKind::OutShopping:
    return "在逛街，对方那时发来的消息你现在才看到";
  case EventKind::BrosGathering:
    return "去了兄弟聚会，对方那时发来的消息你现在才看到";
  case EventKind::SisGathering:
    return "去了姐妹聚会，对方那时发来的消息你现在才看到";
  case EventKind::HavingSex:
    return "在做爱，对方那时发来的消息你现在才看到";
  case EventKind::PeriodScare:
    return "以为月经没来，后来来了，是虚惊一场";
  case EventKind::PregnancyScare:
    return "验出两条杠，后来复查是虚惊一场";
  case EventKind::TakingSpace:
    return SEPARATION_UNREAD;
  case EventKind::TakenAway:
    return "被带走关了一阵，对方那时发来的消息你现在才看到";
  default:
    return std::nullopt;
  }
}

std::optional<std::string> just_now_text(const EventRecord* offline,
                                         const std::pair<EventRecord, bool>* separation,
                                         const EventRecord* scare,
                                         const ActivityRecord* date_back) {
  std::vector<std::string> items;
  if (const EventRecord* e = standard_entry(offline, separation); e != nullptr) {
    if (const auto text = aftermath_text(e->kind)) {
      items.emplace_back(*text);
    }
  }
  if (separation != nullptr) {
    items.emplace_back(separation->second ? SEPARATION_UNREAD : SEPARATION_HONOURED);
  }
  if (scare != nullptr) {
    if (const auto text = aftermath_text(scare->kind)) {
      items.emplace_back(*text);
    }
  }
  if (date_back != nullptr) {
    items.push_back(std::format("你们刚约会回来（{}，{}）", date_back->place, date_back->content));
  }
  if (items.empty()) {
    return std::nullopt;
  }
  return join(items, "；");
}

std::string reactions_context(std::span<const ReactionLine> lines) {
  std::vector<std::string> body;
  for (const ReactionLine& l : lines) {
    const std::string text = collapse_whitespace(l.content);
    const std::string_view emoji = l.emoji;
    const std::string_view who = l.by_other.value_or("你");
    if (!text.empty()) {
      std::string quote;
      std::size_t chars = 0;
      std::size_t pos = 0;
      while (pos < text.size() && chars < REACTION_QUOTE_CHARS) {
        const std::size_t at = pos;
        core::next_char(text, pos);
        quote += std::string_view{text}.substr(at, pos - at);
        ++chars;
      }
      if (core::char_count(text) > REACTION_QUOTE_CHARS) {
        quote += "…";
      }
      body.push_back(l.by_her ? std::format("对方说的「{}」，{}回了 {}", quote, who, emoji)
                              : std::format("你说的「{}」，对方回了 {}", quote, emoji));
      continue;
    }
    if (!l.by_her && l.is_image) {
      body.push_back(std::format("你发的照片，对方回了 {}", emoji));
    } else if (l.by_her && l.is_image) {
      body.push_back(std::format("对方发的图片，{}回了 {}", who, emoji));
    } else if (l.by_her && l.is_action) {
      body.push_back(std::format("对方的动作，{}回了 {}", who, emoji));
    }
  }
  if (body.empty()) {
    return {};
  }
  return "\n\n[reactions]\n" + join(body, "\n");
}

Wearer wearer(const CompanionPersona& persona) {
  const auto gender = meta_str(persona, "gender");
  if (gender == "female") {
    return Wearer::Female;
  }
  if (gender == "male") {
    return Wearer::Male;
  }
  return Wearer::Other;
}

std::optional<std::string> world_clothing(const CompanionPersona& persona) {
  if (persona_traits(persona).setting.has_clothes()) {
    return std::nullopt;
  }
  return std::string{NOTHING_ON};
}

WaterWear WaterWear::of(const CompanionPersona& persona, core::PairRead pair, Rng& rng) {
  const core::PersonaTraits traits = persona_traits(persona);
  return WaterWear{
      .romance_compatible = pair.compatible,
      .wearer = prompt::wearer(persona),
      .virgin = traits.is_virgin,
      .chemistry = pair.chemistry,
      .coin = gen_bool(rng),
      .cold = traits.fear_cold,
      .decorum = traits.decorum,
  };
}

std::optional<core::Undress> WaterWear::undress(EventKind kind, bool fkk) const {
  if (const auto u = core::undressed_by_fkk(kind, fkk, romance_compatible)) {
    return u;
  }
  return core::dressing_undress(kind, decorum);
}

bool WaterWear::virginity_matters(std::optional<EventKind> foreground) const {
  if (!foreground) {
    return false;
  }
  switch (*foreground) {
  case EventKind::SwimmingTogether:
  case EventKind::SunbathingTogether:
  case EventKind::ScubaDivingTogether:
  case EventKind::SurfingTogether:
  case EventKind::WindsurfingTogether:
  case EventKind::HotSpringTogether:
    return could_be_virgin();
  default:
    return false;
  }
}

bool WaterWear::could_be_virgin() const {
  return wearer == Wearer::Female && romance_compatible && virgin &&
         core::tier_index(chemistry) <= 3;
}

std::optional<std::string_view> water_clothing(std::optional<EventKind> foreground,
                                               const WaterWear& wear) {
  if (!foreground) {
    return std::nullopt;
  }
  const EventKind k = *foreground;
  if (core::together_group(k) == core::ActionGroup::Nude) {
    return "什么都没穿";
  }
  switch (k) {
  // Sex left the naturism group: nothing on unless a 1:1 picture's action says otherwise.
  case EventKind::HavingSexTogether:
    return "什么都没穿";
  case EventKind::SwimmingTogether:
  case EventKind::SunbathingTogether:
  case EventKind::ScubaDivingTogether:
  case EventKind::SurfingTogether:
  case EventKind::WindsurfingTogether:
    return swimsuit(wear, true);
  case EventKind::HotSpringTogether:
    if (const auto suit = swimsuit(wear, true)) {
      return suit;
    }
    return towel_line(wear.romance_compatible);
  case EventKind::SaunaTogether:
    return sauna_line(wear);
  default:
    return std::nullopt;
  }
}

std::string_view sauna_line(const WaterWear& wear) {
  constexpr std::string_view BATHROBE = "身上只穿着一件浴袍";
  const std::uint8_t tier = core::tier_index(wear.chemistry);
  if (!wear.romance_compatible) {
    return tier <= 2 ? BATHROBE : towel_line(false);
  }
  switch (tier) {
  case 1:
    return BATHROBE;
  case 2:
    return towel_line(false);
  case 3:
  case 4:
    return towel_line(true);
  default:
    return "什么都没穿";
  }
}

std::string_view towel_line(bool romance_compatible) {
  return romance_compatible ? "身上只松松地裹着一条浴巾" : "身上只裹着一条浴巾";
}

std::optional<std::string_view> swimsuit(const WaterWear& wear, bool naked_top) {
  const std::uint8_t tier = core::tier_index(wear.chemistry);
  const bool naked = naked_top && wear.chemistry >= SWIM_NAKED_CHEMISTRY;
  if (wear.wearer == Wearer::Other) {
    return std::nullopt;
  }
  if (!wear.romance_compatible) {
    return wear.wearer == Wearer::Female ? "plain one-piece swimsuit" : "board shorts";
  }
  if (naked) {
    return "什么都没穿";
  }
  if (wear.wearer == Wearer::Female) {
    if (wear.virgin && tier <= 3) {
      return "navy one-piece swimsuit with name patch and a front drain flap";
    }
    switch (tier) {
    case 1:
      return wear.coin ? "Tankini top" : "Bralette bikini";
    case 2:
      return "Triangle bikini";
    case 3:
      return "Bandeau bikini";
    case 4:
      return "Halter bikini";
    default:
      return "String bikini";
    }
  }
  switch (tier) {
  case 1:
    return "rash guard with board shorts";
  case 2:
    return "board shorts";
  case 3:
    return "swim trunks";
  case 4:
    return "square-cut swim trunks";
  default:
    return "swim briefs";
  }
}

std::string facts_user_message(std::string_view user_msg, std::string_view assistant_msg) {
  return std::format("用户: {}\nAI:   {}", user_msg, assistant_msg);
}

} // namespace eros::server::prompt
