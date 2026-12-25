// SPDX-License-Identifier: MIT
// Upstream's tests of her clothing on a strip, an outfit ask, a passion act and in the cold
// (`prompt.rs`).
#include "prompt/clothing.hpp"
#include "support/prompt_fixtures.hpp"

#include "eros/core/events.hpp"
#include "eros/core/types.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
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
using core::Party;
using core::RemainClothing;
using core::SideClothing;
using core::UserAction;
using core::WearStyle;
using eros::server::routes::UserGender;
using K = core::EventKind;
using prompt::COAT_LINE;
using prompt::half_over;
using prompt::half_undressed;
using prompt::intimacy;
using prompt::Outcomes;
using prompt::Wearer;

constexpr std::string_view NAKED = "什么都没穿";

RemainClothing flag(bool value) { return {.value = RemainClothing::Flag{value}}; }

RemainClothing sides(std::optional<SideClothing> active, std::optional<SideClothing> passive) {
  RemainClothing::Sides both{.active = std::move(active), .passive = std::move(passive)};
  return {.value = std::move(both)};
}

SideClothing half_naked() { return {.value = SideClothing::HalfNaked{}}; }

SideClothing custom(std::string text) { return {.value = SideClothing::Custom{std::move(text)}}; }

UserAction act(RemainClothing remain, std::optional<Party> active = std::nullopt,
               bool ignore_orientation = false) {
  UserAction a = UserAction::sex_together();
  auto& sex = std::get<UserAction::SexTogether>(a.value);
  sex.active = active;
  sex.remain_clothing = std::move(remain);
  sex.ignore_orientation = ignore_orientation;
  return a;
}

UserAction ask_wear(std::optional<WearStyle> style) {
  return UserAction{UserAction::AskWear{.style = style, .name = std::nullopt}};
}

std::vector<K> every_kind() {
  std::vector<K> out{core::EventKind_ALL.begin(), core::EventKind_ALL.end()};
  out.insert(out.end(), core::EventKind_SPECIAL.begin(), core::EventKind_SPECIAL.end());
  return out;
}

} // namespace

TEST_CASE("prompt_clothing::ask_strip_has_five_rungs") {
  constexpr std::array<std::string_view, 5> RUNGS = {
      "脱了外套",         "脱到只剩内衣",     "脱到只剩内裤，上身用手遮着",
      "全脱了，用手遮着", "全脱了，不遮不掩",
  };
  for (std::size_t i = 0; i < RUNGS.size(); ++i) {
    const auto tier = static_cast<std::uint8_t>(i + 1);
    CHECK(prompt::strip_rung(tier, Wearer::Female) == RUNGS.at(i));
    CHECK(prompt::self_stripped_clothing(tier, Wearer::Female, std::nullopt) ==
          "自己" + std::string{RUNGS.at(i)});
  }
  CHECK(prompt::strip_rung(0, Wearer::Female) == RUNGS[0]);
  CHECK(prompt::strip_rung(9, Wearer::Female) == RUNGS[4]);
  // A persona who is not female has nothing to cover at tier 3.
  for (const Wearer w : {Wearer::Male, Wearer::Other}) {
    CHECK(prompt::strip_rung(3, w) == "脱到只剩内裤");
    for (const std::uint8_t tier : std::array<std::uint8_t, 4>{1, 2, 4, 5}) {
      CHECK(prompt::strip_rung(tier, w) == prompt::strip_rung(tier, Wearer::Female));
    }
  }
  // A named outfit is still on at tier 1, and off from tier 2.
  CHECK(prompt::self_stripped_clothing(1, Wearer::Female, "白衬衫") ==
        "自己脱了外套，里面还穿着「白衬衫」");
  CHECK(prompt::self_stripped_clothing(2, Wearer::Female, "白衬衫") == "自己脱到只剩内衣");
  CHECK(prompt::ask_strip_outcomes(2, Wearer::Female) == Outcomes{"脱到只剩内衣", "不脱"});
}

TEST_CASE("prompt_clothing::ask_wear_outcomes_by_style") {
  CHECK(prompt::ask_wear_outcomes(ask_wear(WearStyle::Maid)) == Outcomes{"换上", "不换"});
  CHECK(prompt::ask_wear_outcomes(ask_wear(std::nullopt)) == Outcomes{"换上", "不换"});
  CHECK(prompt::ask_wear_outcomes(ask_wear(WearStyle::Topless)) ==
        Outcomes{"上身脱光，下身不动", "不脱"});
  CHECK(prompt::ask_wear_outcomes(ask_wear(WearStyle::Leaf)) ==
        Outcomes{"只用几片树叶遮着", "不换"});
  CHECK(prompt::ask_wear_outcomes(UserAction{UserAction::AskStrip{}}) == std::nullopt);

  using core::Accessory;
  for (const auto& [accessory, yes, no] :
       std::to_array<std::tuple<Accessory, std::string_view, std::string_view>>({
           {Accessory::Mask, "戴上", "不戴"},
           {Accessory::Necklace, "戴上", "不戴"},
           {Accessory::Earrings, "戴上", "不戴"},
           {Accessory::Lipstick, "涂上", "不涂"},
           {Accessory::Shoes, "穿上", "不穿"},
           {Accessory::Socks, "穿上", "不穿"},
           {Accessory::Stockings, "穿上", "不穿"},
           {Accessory::Hat, "戴上", "不戴"},
           {Accessory::TattooSticker, "贴上", "不贴"},
       })) {
    const UserAction a{UserAction::AskWearAccessory{.accessory = accessory}};
    CHECK(prompt::ask_wear_outcomes(a) == Outcomes{yes, no});
  }
}

TEST_CASE("prompt_clothing::a_stripped_turn_says_what_came_off") {
  CHECK(prompt::stripped_clothing(std::nullopt) == "衣服被对方脱掉了");
  CHECK(prompt::stripped_clothing("红色旗袍") == "「红色旗袍」被对方脱掉了");
  // Derived: her own `strip` event.
  CHECK(prompt::undressed_clothing(std::nullopt) == "刚把衣服脱了");
  CHECK(prompt::undressed_clothing("红色旗袍") == "刚把「红色旗袍」脱了");
}

TEST_CASE("prompt_clothing::leader_follows_the_rule") {
  using prompt::leader;
  CHECK(leader(std::nullopt, UserGender::Male, Wearer::Female) == Party::User);
  CHECK(leader(std::nullopt, UserGender::Female, Wearer::Male) == Party::Persona);
  for (const auto& [user, persona] : std::to_array<std::pair<std::optional<UserGender>, Wearer>>({
           {UserGender::Male, Wearer::Male},
           {UserGender::Male, Wearer::Other},
           {UserGender::Female, Wearer::Female},
           {UserGender::Female, Wearer::Other},
           {std::nullopt, Wearer::Female},
           {std::nullopt, Wearer::Male},
           {std::nullopt, Wearer::Other},
       })) {
    CHECK(leader(std::nullopt, user, persona) == Party::User);
  }
  CHECK(leader(Party::Persona, UserGender::Male, Wearer::Female) == Party::Persona);
  // Derived: `active` wins where the rule would have the persona lead.
  CHECK(leader(Party::User, UserGender::Female, Wearer::Male) == Party::User);
}

TEST_CASE("prompt_clothing::intimacy_reads_each_clothing_shape") {
  // Defaults: male user, female persona: the user leads, both naked.
  const UserAction plain = UserAction::sex_together();
  prompt::Intimacy i = intimacy(&plain, false, std::nullopt, UserGender::Male, Wearer::Female);
  CHECK(i.her_clothing == NAKED);
  CHECK(i.section == "[亲密]\n主动的一方：对方\n对方穿着：什么都没穿");
  CHECK_FALSE(i.kept);
  // Her own ask's row: no action, the same defaults.
  CHECK(intimacy(nullptr, false, std::nullopt, UserGender::Male, Wearer::Female) == i);
  // `true`: both dressed.
  const UserAction dressed = act(flag(true));
  i = intimacy(&dressed, false, std::nullopt, UserGender::Male, Wearer::Female);
  CHECK(i.her_clothing == "穿着衣服");
  CHECK(i.section.ends_with("对方穿着：穿着衣服"));
  CHECK(i.kept);
  // Per side, the persona leading: she wears the active side.
  const RemainClothing two = sides(half_naked(), custom("只穿袜子"));
  const UserAction she_leads = act(two, Party::Persona);
  i = intimacy(&she_leads, false, std::nullopt, UserGender::Male, Wearer::Female);
  CHECK(i.her_clothing == "半裸");
  CHECK(i.section == "[亲密]\n主动的一方：角色\n对方穿着：只穿袜子");
  // The user leading: she wears the passive side; a missing side is naked.
  const UserAction user_leads = act(two, Party::User);
  i = intimacy(&user_leads, false, std::nullopt, UserGender::Male, Wearer::Female);
  CHECK(i.her_clothing == "只穿袜子");
  CHECK(i.section == "[亲密]\n主动的一方：对方\n对方穿着：半裸");
  const UserAction one = act(sides(std::nullopt, half_naked()), Party::User);
  i = intimacy(&one, false, std::nullopt, std::nullopt, Wearer::Other);
  CHECK(i.her_clothing == "半裸");
  CHECK(i.section.ends_with("对方穿着：什么都没穿"));
}

TEST_CASE("prompt_clothing::intimacy_half_undresses_only_with_fkk_and_remain_true") {
  const std::string half = half_undressed("衣服");
  const UserAction kept = act(flag(true));
  const UserAction naked = act(flag(false));
  const auto read = [](const UserAction& a, bool fkk) {
    return intimacy(&a, fkk, std::nullopt, std::nullopt, Wearer::Female);
  };
  CHECK(read(kept, true).her_clothing == half);
  CHECK(read(kept, true).section.ends_with("对方穿着：" + half));
  CHECK(read(kept, false).her_clothing == "穿着衣服");
  CHECK(read(naked, true).her_clothing == NAKED);
  // Sides with fkk: the sides as given, as without fkk.
  const UserAction sided = act(sides(half_naked(), custom("只穿袜子")), Party::Persona);
  CHECK(read(sided, true) == read(sided, false));
  // An act that ignores orientation, an incompatible pair's, is dressed the same.
  CHECK(read(act(flag(true), std::nullopt, true), true).her_clothing == half);
}

TEST_CASE("prompt_clothing::intimacy_keeps_what_she_had_on") {
  const UserAction kept = act(flag(true));
  for (const auto& [fkk, had_on, hers, theirs] : std::to_array<
           std::tuple<bool, std::optional<std::string_view>, std::string_view, std::string_view>>({
           // Without fkk: she stays as she was.
           {false, NAKED, NAKED, NAKED},
           {false, "米色开衫", "米色开衫", "穿着衣服"},
           {false, "米色开衫，解开了一半", "米色开衫，解开了一半", "穿着衣服"},
           {false, std::nullopt, "穿着衣服", "穿着衣服"},
           {false, " ", "穿着衣服", "穿着衣服"},
           // With fkk: that, half undone.
           {true, NAKED, NAKED, NAKED},
           {true, "米色开衫", "米色开衫，解开了一半", "衣服，解开了一半"},
           {true, "米色开衫，解开了一半", "米色开衫，解开了一半", "衣服，解开了一半"},
           {true, "半裸", "半裸", "衣服，解开了一半"},
           {true, std::nullopt, "衣服，解开了一半", "衣服，解开了一半"},
       })) {
    const auto i = intimacy(&kept, fkk, had_on, std::nullopt, Wearer::Female);
    CHECK(i.her_clothing == hers);
    CHECK(i.section == "[亲密]\n主动的一方：对方\n对方穿着：" + std::string{theirs});
  }
  // The other shapes do not read it.
  for (const UserAction& a : {act(flag(false)), act(sides(std::nullopt, std::nullopt))}) {
    CHECK(intimacy(&a, true, "米色开衫", std::nullopt, Wearer::Female) ==
          intimacy(&a, true, std::nullopt, std::nullopt, Wearer::Female));
  }
}

TEST_CASE("prompt_clothing::half_over_reads_each_line") {
  CHECK(half_undressed("Triangle bikini") == "Triangle bikini，解开了一半");
  CHECK(half_over(std::nullopt) == "衣服，解开了一半");
  CHECK(half_over(" ") == "衣服，解开了一半");
  CHECK(half_over(NAKED) == NAKED);
  CHECK(half_over("半裸") == "半裸");
  CHECK(half_over("运动背心，解开了一半") == "运动背心，解开了一半");
  CHECK(half_over(" 运动背心 ") == "运动背心，解开了一半");
}

TEST_CASE("prompt_clothing::coat_applies_on_dry_naked_events") {
  using prompt::coat_applies;
  for (const K k : {
           K::NakedSkiingTogether,
           K::NakedYogaTogether,
           K::NakedHikingTogether,
           K::NakedCatchingFishTogether,
           K::NakedHorseRidingTogether,
           K::NakedDancingTogether,
           K::NakedMassagingTogether,
           K::StreakingTogether,
           K::HavingSexTogether,
       }) {
    CHECK(coat_applies(NAKED, k, true));
    CHECK_FALSE(coat_applies(NAKED, k, false));
  }
  // Bare by `fkk`: kinds with no naturism counterpart.
  for (const K k : {K::WalkingTogether, K::CyclingTogether}) {
    CHECK(core::undressed_by_fkk(k, true, true) == core::Undress::Naked);
    CHECK(coat_applies(NAKED, k, true));
    CHECK_FALSE(coat_applies(NAKED, k, false));
  }
  std::size_t wet = 0;
  for (const K k : every_kind()) {
    if (core::is_wet(k)) {
      ++wet;
      CHECK_FALSE(coat_applies(NAKED, k, true));
    } else if (core::together_group(k) == core::ActionGroup::Nude) {
      CHECK(coat_applies(NAKED, k, true));
    }
  }
  CHECK(wet == 12);
  CHECK_FALSE(coat_applies(NAKED, K::SunbathingTogether, true));
  const std::string half = half_over("瑜伽服");
  for (const std::string_view line : {
           std::string_view{"String bikini"},
           std::string_view{"plain one-piece swimsuit"},
           std::string_view{"半裸"},
           std::string_view{half},
           prompt::towel_line(true),
           std::string_view{"身上只穿着一件浴袍"},
           COAT_LINE,
           std::string_view{""},
       }) {
    CHECK_FALSE(coat_applies(line, K::NakedSkiingTogether, true));
  }
}

TEST_CASE("prompt_clothing::the_coat_reads_as_naked") {
  CHECK(prompt::is_naked_line(NAKED));
  CHECK(prompt::is_naked_line(COAT_LINE));
  CHECK_FALSE(prompt::is_naked_line("半裸"));
  CHECK_FALSE(prompt::is_naked_line("上身什么都没穿"));
  CHECK(half_over(COAT_LINE) == COAT_LINE);
  const UserAction kept = act(flag(true));
  for (const bool fkk : {false, true}) {
    const auto i = intimacy(&kept, fkk, COAT_LINE, std::nullopt, Wearer::Female);
    CHECK(i.her_clothing == COAT_LINE);
    CHECK(i.section.ends_with("对方穿着：什么都没穿"));
  }
}
