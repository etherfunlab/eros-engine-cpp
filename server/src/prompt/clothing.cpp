// SPDX-License-Identifier: MIT
// Upstream's `prompt.rs`, her clothing when it comes off or is asked for.
#include "prompt/clothing.hpp"

#include "eros/core/events.hpp"
#include "eros/core/text.hpp"

#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

namespace eros::server::prompt {

namespace {

using core::Party;
using core::RemainClothing;
using core::SideClothing;
using core::UserAction;
using core::WearStyle;

// Both sides of a passion act that keeps them as they are, when nothing else is known.
constexpr std::string_view DRESSED = "穿着衣服";

// Half naked, which names no garment.
constexpr std::string_view HALF_NAKED = "半裸";

// What one side of the act wears; a missing side is naked.
std::string side(const std::optional<SideClothing>& s) {
  if (s) {
    if (const auto* custom = std::get_if<SideClothing::Custom>(&s->value)) {
      return custom->_0;
    }
    if (std::holds_alternative<SideClothing::HalfNaked>(s->value)) {
      return std::string{HALF_NAKED};
    }
  }
  return std::string{NOTHING_ON};
}

// Hers and the user's when both stay as they are (`remain_clothing: true`).
std::pair<std::string, std::string> kept_on(bool fkk, std::optional<std::string_view> had_on) {
  const std::string_view line = core::trim(had_on.value_or(""));
  std::string hers = fkk ? half_over(had_on) : std::string{line.empty() ? DRESSED : line};
  std::string theirs{DRESSED};
  if (is_naked_line(hers)) {
    theirs = NOTHING_ON;
  } else if (fkk) {
    theirs = half_undressed("衣服");
  }
  return {std::move(hers), std::move(theirs)};
}

} // namespace

std::string_view strip_rung(std::uint8_t chem_tier, Wearer wearer) {
  switch (chem_tier) {
  case 0:
  case 1:
    return "脱了外套";
  case 2:
    return "脱到只剩内衣";
  case 3:
    return wearer == Wearer::Female ? "脱到只剩内裤，上身用手遮着" : "脱到只剩内裤";
  case 4:
    return "全脱了，用手遮着";
  default:
    return "全脱了，不遮不掩";
  }
}

std::string self_stripped_clothing(std::uint8_t chem_tier, Wearer wearer,
                                   std::optional<std::string_view> outfit) {
  const std::string_view rung = strip_rung(chem_tier, wearer);
  if (outfit && chem_tier <= 1) {
    return std::format("自己{}，里面还穿着「{}」", rung, *outfit);
  }
  return std::format("自己{}", rung);
}

Outcomes ask_strip_outcomes(std::uint8_t chem_tier, Wearer wearer) {
  return {strip_rung(chem_tier, wearer), "不脱"};
}

std::optional<Outcomes> ask_wear_outcomes(const UserAction& a) {
  if (const auto* ask = std::get_if<UserAction::AskWear>(&a.value)) {
    if (ask->style == WearStyle::Topless) {
      return Outcomes{"上身脱光，下身不动", "不脱"};
    }
    if (ask->style == WearStyle::Leaf) {
      return Outcomes{"只用几片树叶遮着", "不换"};
    }
    return Outcomes{"换上", "不换"};
  }
  if (const auto* ask = std::get_if<UserAction::AskWearAccessory>(&a.value)) {
    return Outcomes{core::verb(ask->accessory), core::refusal(ask->accessory)};
  }
  return std::nullopt;
}

std::string stripped_clothing(std::optional<std::string_view> outfit) {
  return outfit ? std::format("「{}」被对方脱掉了", *outfit) : "衣服被对方脱掉了";
}

std::string undressed_clothing(std::optional<std::string_view> outfit) {
  return outfit ? std::format("刚把「{}」脱了", *outfit) : "刚把衣服脱了";
}

Party leader(std::optional<Party> active, std::optional<routes::UserGender> user, Wearer persona) {
  if (active) {
    return *active;
  }
  return user == routes::UserGender::Female && persona == Wearer::Male ? Party::Persona
                                                                       : Party::User;
}

std::string half_undressed(std::string_view base) { return std::string{base} + "，解开了一半"; }

std::string half_over(std::optional<std::string_view> line) {
  const std::string_view l = core::trim(line.value_or(""));
  if (l.empty()) {
    return half_undressed("衣服");
  }
  if (is_naked_line(l) || l == HALF_NAKED || l.ends_with("，解开了一半")) {
    return std::string{l};
  }
  return half_undressed(l);
}

bool is_naked_line(std::string_view line) { return line == NOTHING_ON || line == COAT_LINE; }

bool coat_applies(std::string_view line, core::EventKind kind, bool cold) {
  return cold && line == NOTHING_ON && !core::is_wet(kind) &&
         kind != core::EventKind::SunbathingTogether;
}

Intimacy intimacy(const UserAction* act, bool fkk, std::optional<std::string_view> had_on,
                  std::optional<routes::UserGender> user, Wearer persona) {
  const auto* sex = act == nullptr ? nullptr : std::get_if<UserAction::SexTogether>(&act->value);
  const RemainClothing remain = sex == nullptr ? RemainClothing{} : sex->remain_clothing;
  const Party lead = leader(sex == nullptr ? std::nullopt : sex->active, user, persona);

  std::string hers{NOTHING_ON};
  std::string theirs{NOTHING_ON};
  bool kept = false;
  if (const auto* sides = std::get_if<RemainClothing::Sides>(&remain.value)) {
    const bool leads = lead == Party::Persona;
    hers = side(leads ? sides->active : sides->passive);
    theirs = side(leads ? sides->passive : sides->active);
  } else if (std::get<RemainClothing::Flag>(remain.value)._0) {
    kept = true;
    std::tie(hers, theirs) = kept_on(fkk, had_on);
  }
  return {
      .her_clothing = std::move(hers),
      .section = std::format("[亲密]\n"
                             "主动的一方：{}\n"
                             "对方穿着：{}",
                             lead == Party::Persona ? "角色" : "对方", theirs),
      .kept = kept,
  };
}

} // namespace eros::server::prompt
