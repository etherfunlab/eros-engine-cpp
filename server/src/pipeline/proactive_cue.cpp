// SPDX-License-Identifier: MIT
#include "pipeline/proactive_cue.hpp"

#include "prompt/clothing.hpp"
#include "prompt/prompt.hpp"
#include "routes/views.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"

#include <cstdint>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

namespace eros::server::pipeline::proactive {

namespace {

using core::EventKind;

constexpr std::string_view FIRST_MEET_CUE = "（你们还没聊过。对方刚打开和你的聊天，还没说话。）";
constexpr std::string_view RETURNING_SAME_DAY_CUE =
    "（对方隔了不到一天又打开和你的聊天，还没说话。）";
constexpr std::string_view COLD_WAR_CUE =
    "（你对对方的耐心被磨光了。你决定不再给对方好脸色，告诉对方你现在不想好好说话。）";

// The lowest intimacy rung at which she says she wants what she found: below it she only notices
// it.
constexpr std::uint8_t FIND_WANT_MIN_RUNG = 2;

std::string_view ask_text(LifeChoiceKind kind) {
  switch (kind) {
  case LifeChoiceKind::AskForSpace:
    throw std::logic_error("a retired ask_for_space is never asked");
  case LifeChoiceKind::SleepTogether:
    return "（你们最近越来越亲密，你很想和对方更进一步。你决定主动开口，问对方愿不愿意和你上床，希"
           "望对方给你一个答复。）";
  case LifeChoiceKind::Propose:
    return "（你越来越确定想和对方共度一生。你决定郑重地向对方求婚，希望对方给你一个答复。）";
  case LifeChoiceKind::BatheTogether:
    return "（你们最近越来越亲密，你很想和对方一起洗个澡。你决定主动开口，问对方愿不愿意和你一起洗"
           "，希望对方给你一个答复。）";
  case LifeChoiceKind::TravelTogether:
    return "（你们最近相处得很舒服，你很想和对方一起出去走走。你决定主动开口，提议一起去旅行，希望"
           "对方给你一个答复。）";
  case LifeChoiceKind::Confess:
    return "（你发现自己喜欢上对方了。你决定郑重地向对方告白，问对方愿不愿意和你在一起，希望对方给"
           "你一个答复。）";
  case LifeChoiceKind::PartnerUp:
    return "（你越来越觉得对方是值得托付的人。你决定郑重地提出和对方结成伙伴，希望对方给你一个答复"
           "。）";
  case LifeChoiceKind::BreakUp:
    return "（这段冷战让你心灰意冷。你决定郑重地向对方提出分手，希望对方给你一个答复。）";
  case LifeChoiceKind::FallAsleepTogether:
    return "（你们最近越来越亲近，你很想今晚和对方睡在一起，只是躺在一起睡觉。你决定主动开口，问对"
           "方愿不愿意，希望对方给你一个答复。）";
  case LifeChoiceKind::EatTogether:
    return "（你们最近相处得很舒服，你想和对方一起吃顿饭。你决定主动开口，约对方一起吃饭，希望对方"
           "给你一个答复。）";
  case LifeChoiceKind::FormalDinner:
    return "（你们最近越来越亲密，你很想和对方好好吃一顿正式的大餐。你决定主动开口，约对方一起去，"
           "希望对方给你一个答复。）";
  case LifeChoiceKind::BailOut:
    return "（你刚才被警察拦下问话，结果被抓了。你联系对方，问对方愿不愿意来保释你，希望对方给你一"
           "个答复。）";
  }
  return "";
}

std::string_view answer_text(LifeChoiceKind kind, bool accepted) {
  switch (kind) {
  case LifeChoiceKind::AskForSpace:
    throw std::logic_error("a retired ask_for_space is never answered");
  case LifeChoiceKind::SleepTogether:
    return accepted ? "（对方答应了你的邀请。）" : "（对方拒绝了你的邀请，你有点失落。）";
  case LifeChoiceKind::Propose:
    return accepted ? "（对方答应了你的求婚。）" : "（对方拒绝了你的求婚，你心里很难受。）";
  case LifeChoiceKind::BatheTogether:
    return accepted ? "（对方答应了和你一起洗澡，你们现在一起泡在浴缸里。）"
                    : "（对方没有答应和你一起洗澡，你有点失落。）";
  case LifeChoiceKind::TravelTogether:
    if (accepted) {
      throw std::logic_error("an accepted trip is TravelAgreed");
    }
    return "（对方没有答应和你一起去旅行，你有点失落。）";
  case LifeChoiceKind::Confess:
    return accepted ? "（对方答应了你的告白。）" : "（对方拒绝了你的告白，你心里很难受。）";
  case LifeChoiceKind::PartnerUp:
    return accepted ? "（对方答应了和你结成伙伴。）" : "（对方没有答应和你结成伙伴，你有点失落。）";
  case LifeChoiceKind::BreakUp:
    return accepted ? "（对方同意了分手。）" : "（对方不同意分手，你们还在冷战。）";
  case LifeChoiceKind::FallAsleepTogether:
    return accepted ? "（对方答应了，你们现在一起躺下睡觉。）"
                    : "（对方拒绝了你的邀请，你有点失落。）";
  case LifeChoiceKind::EatTogether:
    return accepted ? "（对方答应了和你一起吃饭，你们现在坐下来一起吃。）"
                    : "（对方没有答应和你一起吃饭，你有点失落。）";
  case LifeChoiceKind::FormalDinner:
    return accepted ? "（对方答应了和你一起吃正式大餐，你们现在已经入座。）"
                    : "（对方没有答应和你一起吃正式大餐，你有点失落。）";
  case LifeChoiceKind::BailOut:
    return accepted ? "（对方答应保释你，你被放出来了。）"
                    : "（对方没有保释你。你被带走了，要关上十二个小时，这段时间你联系不上对方。）";
  }
  return "";
}

// A cue without its closing bracket.
std::string_view unclosed(std::string_view cue) {
  return core::trim_end_matches(cue, [](char32_t c) { return c == U'）'; });
}

// A shopping find's cue: noticed in passing at rung 1; from rung 2 she wants it, and a persona with
// a `tip_personality` tells it in that voice. `measure` and `noun` name the thing: 一个 and 包.
std::string find_cue(std::string_view measure, std::string_view noun, std::uint8_t rung,
                     std::optional<std::string_view> tip_personality) {
  if (rung < FIND_WANT_MIN_RUNG) {
    return std::format("（你在逛街，随手看到{}挺好看的{}。）", measure, noun);
  }
  const std::string want = std::format("你在逛街，看到{}特别喜欢的{}，很想要。", measure, noun);
  const std::string_view voice =
      tip_personality ? core::trim(*tip_personality) : std::string_view{};
  if (voice.empty()) {
    return std::format("（{}）", want);
  }
  return std::format("（{}代入你「{}」的打赏人格，把这份心动告诉对方。）", want, voice);
}

// `cue` with her being carsick before its closing bracket, for a persona who gets so on a bus, in a
// taxi or in a carriage; `cue` as it is for anyone else and any other kind.
std::string carsick_cue(EventKind kind, const core::PersonaTraits& traits, std::string cue) {
  const bool on_wheels =
      kind == EventKind::OnABus || kind == EventKind::OnATaxi || kind == EventKind::OnACarriage;
  if (!traits.carsick || !on_wheels) {
    return cue;
  }
  return std::format("{}你晕车了，有点难受。）", unclosed(cue));
}

// `plain_kind_cue`: what the kind alone says. A background's cue carries its length. `picture`: the
// message carries her picture, so a selfie's cue says she sent it.
std::string plain_kind_cue(EventKind kind, core::Duration lasts, std::uint8_t rung,
                           const core::PersonaTraits& traits,
                           std::optional<std::string_view> tip_personality, bool picture) {
  using enum EventKind;
  switch (kind) {
  case PoliceEncounter:
    return "（你刚在外面被警察拦下来问话。）";
  case AnimalEncounter:
    return "（你刚在路上遇到了一只小动物。）";
  case HitStranger:
    return "（你刚动手打了一个路人。）";
  case HitSuperior:
    return "（你刚动手打了上级。）";
  case HitClient:
    return "（你刚动手打了一个客户。）";
  case SuddenDesire:
    return "（你突然很想要。）";
  case Showering:
    return "（你准备去洗澡了。）";
  case Bathing:
    return "（你正在泡澡。）";
  case OnTheWay:
    return "（你正在赶路。）";
  case PeriodScare:
    return "（按日子月经这两天就该来了，身体却一点动静都没有，你心里有点慌。）";
  case PregnancyScare:
    return "（你刚验了孕，验出两条杠，整个人都懵了。）";
  case GotBumped:
    return "（你刚走在路上，被擦撞了一下。）";
  case WantQuarrel:
    return "（你现在心里憋着火，很想跟对方吵一架。）";
  case WantQuarrelStranger:
    return "（你刚在外面被一个路人惹到了，很想跟那人吵一架。）";
  case WantQuarrelSuperior:
    return "（你现在对上级憋着火，很想跟上级吵一架。）";
  case WantQuarrelClient:
    return "（你现在对一个客户憋着火，很想跟那个客户吵一架。）";
  case ScoldedByStranger:
    return "（你刚在外面被一个路人骂了一顿。）";
  case ScoldedBySuperior:
    return "（你刚被上级骂了一顿。）";
  case ScoldedByClient:
    return "（你刚被一个客户骂了一顿。）";
  case SawBag:
    return find_cue("一个", "包", rung, tip_personality);
  case SawClothes:
    return find_cue("一件", "衣服", rung, tip_personality);
  case AdmiringScenery:
    return "（你正在看眼前的风景，看得有点出神。）";
  case AdmiringArt:
    return "（你正在看展，眼前有一件作品让你停了下来。）";
  case TakingSelfie:
    return picture ? "（你刚拍了一张自拍，发给了对方。）"
                   : "（你刚拍了一张自拍，想发给对方看看。）";
  case Strip:
    return picture ? "（你刚脱掉衣服拍了一张，发给了对方。）" : "（你刚脱了衣服，想让对方看看。）";
  case OnTheRoad:
    return "（你正在路上，这一趟要走好几个小时。）";
  case WatchingShow:
    return "（你正在看一场演出。）";
  case BirdEncounter:
    return "（你刚看到一只鸟停在不远处。）";
  case ExWantsBack:
    return "（你的前任刚来找你，说想复合。）";
  case WantToQuitJob:
    return "（你刚冒出想辞职的念头。）";
  case PonderingLife:
    return "（你刚一个人发呆，在想人生的事。）";
  case Streaking:
    return "（你刚一时兴起，脱光了跑了一圈。）";
  case WantToSeeSea:
    return "（你现在很想去看海。）";
  case WantHotSpring:
    return "（你现在很想去泡温泉。）";
  case WantSauna:
    return "（你现在很想去洗桑拿。）";
  case GotLost:
    return "（你刚迷了路，找不到要去的地方。）";
  case Drinking:
    return "（你正在喝酒。）";
  case Smoking:
    return "（你正在抽烟。）";
  case SmokingWeed:
    return "（你正在抽大麻。）";
  case JustHaveSex:
    return "（你刚和人做完爱。）";
  case Masturbating:
    return "（你正在自慰。）";
  case MissedRide:
    return "（你刚没赶上车。）";
  case OnABoat:
    return "（你正在坐船。）";
  case OnACruise:
    return "（你正在游轮上。）";
  case OnABus:
    return "（你正在坐大巴。）";
  case OnATrain:
    return "（你正在坐火车。）";
  case OnAPlane:
    return "（你正在飞机上。）";
  case Driving:
    return "（你正在开车。）";
  case OnATaxi:
    return "（你正在出租车上。）";
  case OnACarriage:
    return "（你正在马车上。）";
  case UsingToilet:
    return "（你正在上厕所。）";
  case Raining:
    return "（外面下雨了。）";
  case Thundering:
    return "（外面打雷了。）";
  case DoingMakeup:
    return "（你正在化妆。）";
  case ChangingClothes:
    return "（你正在换衣服。）";
  case FlashOfInspiration:
    return "（你突然灵光一闪，有了个点子。）";
  case Creating:
    return "（你正在创作。）";
  case WatchingTv:
    return "（你正在看电视。）";
  case ListeningToRadio:
    return "（你正在听广播。）";
  case ReadingNewspaper:
    return "（你正在看报纸。）";
  case WantToPlayWater:
    return "（你现在很想去玩水。）";
  case WantToSwim:
    return "（你现在很想去游泳。）";
  case Snowing:
    return "（外面下雪了。）";
  case WantToGoOut:
    return "（你现在很想出门走走。）";
  case WantToGoHome:
    return "（你现在很想回家。）";
  case TempWork:
    return "（你刚临时接到一份工作，得马上去处理。）";
  case ExMessage:
    return "（你的前任刚给你发来消息。）";
  case GotHitByStranger:
    return "（你刚被一个路人打了。）";
  case GotHitBySuperior:
    return "（你刚被上级打了。）";
  case GotHitByClient:
    return "（你刚被一个客户打了。）";
  case Breakup:
    return "（你刚和交往的人分手了。）";
  case WorkingOut:
    return "（你正在健身。）";
  case Reading:
    return "（你正在看书。）";
  case Gaming:
    return "（你正在打游戏。）";
  case Unwell:
    return "（你现在有点不舒服。）";
  case Irritable:
    return "（你现在心里很烦躁。）";
  case Busy:
    return "（你接下来要忙一阵，这段时间顾不上看手机。）";
  case InBattle:
    return "（你接下来要去打一场硬仗，一段时间顾不上手机。）";
  case OutShopping:
    return traits.female ? "（你接下来要出门逛街，这段时间顾不上看手机。）"
                         : "（你正在外面逛街。）";
  case Sick:
    return std::format("（你生病了，大概要 {}才会好。）", prompt::span_text(lasts));
  case Period:
    return "（你的月经来了。）";
  case Hospitalized:
    return std::format("（你刚住进医院，大概要住 {}。）", prompt::span_text(lasts));
  case PostSurgery:
    return std::format("（你刚做完一场手术，大概要恢复 {}。）", prompt::span_text(lasts));
  case BusinessTrip:
    return std::format("（你刚出发去外地出差，要待 {}。）", prompt::span_text(lasts));
  case ShortTrip:
    return std::format("（你刚出发去短途旅行，要玩 {}。）", prompt::span_text(lasts));
  case LongTrip:
    return std::format("（你刚出发去长途旅行，要去 {}。）", prompt::span_text(lasts));
  case HometownVisit:
    return std::format("（你刚动身回老家，要待 {}。）", prompt::span_text(lasts));
  default:
    throw std::logic_error(std::format("{} is never told", core::as_str(kind)));
  }
}

// How the cue of a foreground opens during a background or, for `Period`, during her period; none
// for a foreground kind.
std::optional<std::string_view> background_state(EventKind kind) {
  using enum EventKind;
  switch (kind) {
  case Sick:
    return "你正在生病";
  case Period:
    return "你正在经期";
  case Hospitalized:
    return "你正在住院";
  case PostSurgery:
    return "你刚做完手术，还在恢复";
  case BusinessTrip:
    return "你正在外地出差";
  case ShortTrip:
    return "你正在短途旅行";
  case LongTrip:
    return "你正在长途旅行";
  case HometownVisit:
    return "你正在老家";
  default:
    return std::nullopt;
  }
}

// What an incident's cue adds after its own sentence: that the user was not there and does not
// know, and, for most, that she picks up her phone to tell them. Without it the model reads the
// cue as a scene the two of them share. None for every other kind.
std::optional<std::string_view> absence(EventKind kind) {
  using enum EventKind;
  switch (kind) {
  case HitStranger:
  case HitSuperior:
  case HitClient:
  case GotHitByStranger:
  case GotHitBySuperior:
  case GotHitByClient:
  case ScoldedByStranger:
  case ScoldedBySuperior:
  case ScoldedByClient:
  case GotBumped:
  case PoliceEncounter:
  case ExWantsBack:
  case JustHaveSex:
  case AnimalEncounter:
  case BirdEncounter:
  case GotLost:
  case MissedRide:
  case TempWork:
  case ExMessage:
  case Breakup:
  case PregnancyScare:
  case PeriodScare:
  case Streaking:
    return "对方当时不在场，还不知道这件事。你拿起手机，想跟对方说说。";
  case WantQuarrelStranger:
  case WantQuarrelSuperior:
  case WantQuarrelClient:
    return "对方当时不在场，还不知道这件事。";
  default:
    return std::nullopt;
  }
}

// The whole cue of a kind that has one of its own while the two travel together.
std::optional<std::string_view> together_cue(EventKind kind) {
  using enum EventKind;
  switch (kind) {
  case GotLost:
    return "（你们一起出来玩，刚迷了路。）";
  case MissedRide:
    return "（你们一起出来玩，刚没赶上车。）";
  case OnABoat:
    return "（你们一起出来玩，正在坐船。）";
  case OnACruise:
    return "（你们一起出来玩，正在游轮上。）";
  case OnABus:
    return "（你们一起出来玩，正在坐大巴。）";
  case OnATrain:
    return "（你们一起出来玩，正在坐火车。）";
  case OnAPlane:
    return "（你们一起出来玩，正在飞机上。）";
  case Driving:
    return "（你们一起出来玩，正开车在路上。）";
  case OnATaxi:
    return "（你们一起出来玩，正在出租车上。）";
  case OnACarriage:
    return "（你们一起出来玩，正在马车上。）";
  case Raining:
    return "（你们一起出来玩，外面下雨了。）";
  case Snowing:
    return "（你们一起出来玩，外面下雪了。）";
  case Thundering:
    return "（你们一起出来玩，外面打雷了。）";
  case DoingMakeup:
    return "（你们一起出来玩，正在化妆。）";
  case ChangingClothes:
    return "（你们一起出来玩，正在换衣服。）";
  case FlashOfInspiration:
    return "（你们一起出来玩，你突然灵光一闪，有了个点子。）";
  case Creating:
    return "（你们一起出来玩，你正在创作。）";
  default:
    return std::nullopt;
  }
}

// `event_cue`: the kind's cue, with `absence` before its closing bracket unless the two travel
// together, opened with the background's state when one is under way, then with her period:
// 「（你正在外地出差。你正在经期。你刚在路上遇到了一只小动物。…）」.
std::string event_cue(const Occasion::Event& event, std::uint8_t rung,
                      const core::PersonaTraits& traits,
                      std::optional<std::string_view> tip_personality) {
  const EventKind kind = event.kind;
  const bool together = event.background == EventKind::TravelingTogether;
  if (together) {
    if (const auto own = together_cue(kind)) {
      return carsick_cue(kind, traits, std::string(*own));
    }
  }
  std::string cue = carsick_cue(
      kind, traits,
      plain_kind_cue(kind, event.lasts, rung, traits, tip_personality, event.image.has_value()));
  if (const auto sentences = absence(kind); sentences && !together) {
    cue = std::format("{}{}）", unclosed(cue), *sentences);
  }
  std::string opening;
  if (const auto state = event.background.and_then(background_state)) {
    opening += std::format("{}。", *state);
  }
  if (event.on_period) {
    opening += std::format("{}。", background_state(EventKind::Period).value_or(""));
  }
  if (opening.empty()) {
    return cue;
  }
  const std::string_view inner =
      core::trim_start_matches(unclosed(cue), [](char32_t c) { return c == U'（'; });
  return std::format("（{}{}）", opening, inner);
}

struct LifeChoiceText {
  std::string operator()(const LifeChoiceCue::Ask& cue) const {
    return std::string(ask_text(cue.kind));
  }
  std::string operator()(const LifeChoiceCue::TravelAgreed& cue) const {
    return std::format("（对方答应了和你一起去旅行，你们接下来要一起玩 {}。）",
                       prompt::span_text(core::Duration::hours(cue.hours)));
  }
  std::string operator()(const LifeChoiceCue::ShowerAgreed& /*cue*/) const {
    return "（对方答应了和你一起洗澡，你们现在一起站在花洒下。）";
  }
  std::string operator()(const LifeChoiceCue::Answered& cue) const {
    return std::string(answer_text(cue.kind, cue.accepted));
  }
};

struct OccasionText {
  std::uint8_t rung;
  const core::PersonaTraits& traits;
  std::optional<std::string_view> tip_personality;

  std::string operator()(const Occasion::Holiday& /*why*/) const { return std::string(OPEN_CUE); }
  std::string operator()(const Occasion::Birthday& /*why*/) const { return std::string(OPEN_CUE); }
  std::string operator()(const Occasion::FirstMeet& /*why*/) const {
    return std::string(FIRST_MEET_CUE);
  }
  std::string operator()(const Occasion::Returning& why) const {
    return why.gap_days == 0
               ? std::string(RETURNING_SAME_DAY_CUE)
               : std::format("（对方隔了 {} 天又打开和你的聊天，还没说话。）", why.gap_days);
  }
  std::string operator()(const Occasion::JustOpened& /*why*/) const {
    return std::string(OPEN_CUE);
  }
  std::string operator()(const Occasion::CheckIn& /*why*/) const {
    return std::string(CHECK_IN_CUE);
  }
  std::string operator()(const Occasion::Event& why) const {
    return event_cue(why, rung, traits, tip_personality);
  }
  std::string operator()(const Occasion::LifeChoice& why) const { return why.cue.text(); }
  std::string operator()(const Occasion::ColdWar& /*why*/) const {
    return std::string(COLD_WAR_CUE);
  }
};

} // namespace

std::string LifeChoiceCue::text() const { return std::visit(LifeChoiceText{}, value); }

bool Occasion::erotic_moment() const {
  if (const auto* event = std::get_if<Event>(&value)) {
    return event->kind == EventKind::SuddenDesire;
  }
  const auto* choice = std::get_if<LifeChoice>(&value);
  if (choice == nullptr) {
    return false;
  }
  if (std::holds_alternative<LifeChoiceCue::ShowerAgreed>(choice->cue.value)) {
    return true;
  }
  const auto* answered = std::get_if<LifeChoiceCue::Answered>(&choice->cue.value);
  return answered != nullptr && answered->accepted &&
         (answered->kind == LifeChoiceKind::SleepTogether ||
          answered->kind == LifeChoiceKind::BatheTogether);
}

std::string_view Occasion::name() const {
  return routes::as_str(static_cast<routes::GreetingOccasion>(value.index()));
}

std::string Occasion::cue(std::uint8_t rung, const core::PersonaTraits& traits,
                          std::optional<std::string_view> tip_personality) const {
  return std::visit(
      OccasionText{.rung = rung, .traits = traits, .tip_personality = tip_personality}, value);
}

std::optional<std::string> event_clothing(EventKind kind,
                                          const std::optional<std::string>& outfit) {
  return kind == EventKind::Strip ? prompt::undressed_clothing(outfit) : outfit;
}

} // namespace eros::server::pipeline::proactive
