// SPDX-License-Identifier: MIT
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

using namespace eros::core;

namespace {

using Consumed = std::optional<std::pair<GivenItem, std::uint8_t>>;

Consumed took(GivenItem item, std::uint8_t quantity) { return {{item, quantity}}; }

// A user action of the variant `V`.
template <class V> UserAction act(V variant = V{}) { return UserAction{std::move(variant)}; }

UserAction give(GivenItem item, std::optional<std::string> name, std::uint8_t quantity) {
  return act(UserAction::Give{.item = item, .name = std::move(name), .quantity = quantity});
}

UserAction gift(ItemKind kind, std::string name) {
  return act(UserAction::Gift{.kind = kind, .name = std::move(name)});
}

UserAction date(DateDuration duration, std::string place, std::string content) {
  return act(UserAction::Date{
      .duration = duration,
      .place = std::move(place),
      .content = std::move(content),
  });
}

UserAction sex(std::optional<std::string> name, std::optional<Party> active,
               RemainClothing remain_clothing, bool ignore_orientation, bool protection) {
  return act(UserAction::SexTogether{
      .name = std::move(name),
      .active = active,
      .remain_clothing = std::move(remain_clothing),
      .ignore_orientation = ignore_orientation,
      .protection = protection,
  });
}

UserAction wearing(std::optional<WearStyle> style, std::optional<std::string> name) {
  return act(UserAction::AskWear{.style = style, .name = std::move(name)});
}

Json parse(std::string_view text) { return Json::parse(text); }

Json str(std::string_view text) { return std::string{text}; }

template <class T> Json to_value(const T& value) { return Json(value); }

template <class T> T from_value(const Json& value) { return value.get<T>(); }

template <class E, std::size_t N>
void check_wire_table(const std::array<std::pair<E, std::string_view>, N>& table) {
  for (const auto& [value, wire] : table) {
    REQUIRE(to_value(value) == str(wire));
    REQUIRE(from_value<E>(str(wire)) == value);
  }
}

template <class E> void check_rejects_unknown() {
  REQUIRE_THROWS_AS(from_value<E>(str("no_such_variant")), Json::exception);
}

// One of every action: each unit variant and one of each payload variant.
std::vector<UserAction> all_actions() {
  return {
      give(GivenItem::Food, std::nullopt, 1),
      act<UserAction::Kiss>(),
      act<UserAction::Hug>(),
      act<UserAction::Touch>(),
      act<UserAction::Lick>(),
      act<UserAction::FrenchKiss>(),
      act<UserAction::HugFromBehind>(),
      act<UserAction::Tease>(),
      act<UserAction::Pat>(),
      act<UserAction::Wink>(),
      act<UserAction::Blink>(),
      act<UserAction::AskMassage>(),
      UserAction::ask_dancing(),
      act<UserAction::Photo>(),
      act<UserAction::Bluff>(),
      act<UserAction::Threaten>(),
      act<UserAction::Trick>(),
      act<UserAction::Strip>(),
      act<UserAction::AskStrip>(),
      UserAction::ask_wear(),
      act(UserAction::AskWearAccessory{Accessory::Necklace}),
      act<UserAction::ShowerTogether>(),
      act<UserAction::BathTogether>(),
      act<UserAction::SaunaTogether>(),
      act<UserAction::ToiletTogether>(),
      act<UserAction::SmokeTogether>(),
      act<UserAction::FallAsleepTogether>(),
      UserAction::sex_together(),
      act<UserAction::WalkTogether>(),
      act<UserAction::SmokeWeedTogether>(),
      act<UserAction::JogTogether>(),
      act<UserAction::YogaTogether>(),
      act<UserAction::StargazeTogether>(),
      act<UserAction::RideHorseTogether>(),
      act<UserAction::StreakTogether>(),
      act<UserAction::DrinkTogether>(),
      act<UserAction::Propose>(),
      act<UserAction::BreakUp>(),
      act<UserAction::HotSpringTogether>(),
      act<UserAction::FightTogether>(),
      act<UserAction::WorkoutTogether>(),
      act<UserAction::SwimTogether>(),
      act<UserAction::CycleTogether>(),
      act<UserAction::HikeTogether>(),
      UserAction::dance_together(),
      act<UserAction::AdventureTogether>(),
      act<UserAction::PlayWithFireTogether>(),
      act<UserAction::SingTogether>(),
      act<UserAction::SkinnyDipTogether>(),
      act<UserAction::CommitCrimeTogether>(),
      act<UserAction::FishTogether>(),
      act<UserAction::RideHorseNakedTogether>(),
      act<UserAction::YogaNakedTogether>(),
      act<UserAction::HikeNakedTogether>(),
      act<UserAction::ScubaDiveTogether>(),
      act<UserAction::FreeDiveTogether>(),
      act<UserAction::SkiTogether>(),
      act<UserAction::SkiNakedTogether>(),
      act<UserAction::SurfTogether>(),
      act<UserAction::WindsurfTogether>(),
      act<UserAction::SurfNakedTogether>(),
      act<UserAction::HotSpringNakedTogether>(),
      UserAction::dance_naked_together(),
      act<UserAction::MassageTogether>(),
      act<UserAction::MassageNakedTogether>(),
      act<UserAction::FarmTogether>(),
      act<UserAction::CatchFishTogether>(),
      act<UserAction::CatchFishNakedTogether>(),
      act<UserAction::SeafoodTogether>(),
      act(UserAction::CustomTogether{"x"}),
      act<UserAction::Challenge>(),
      act<UserAction::Bet>(),
      act<UserAction::PlayMahjong>(),
      act<UserAction::PlayPoker>(),
      act<UserAction::ChallengeCooking>(),
      act(UserAction::Custom{"x"}),
      act(UserAction::Tip{5.0}),
      gift(ItemKind::Item, "x"),
      date(DateDuration::Short, "海边", "看海"),
  };
}

using DanceWord = std::tuple<DanceStyle, std::string_view, std::string_view>;

constexpr auto DANCE_WORDS = std::to_array<DanceWord>({
    {DanceStyle::Ballroom, "ballroom", "交际舞"},
    {DanceStyle::Courtly, "courtly", "宫廷舞"},
    {DanceStyle::Sexy, "sexy", "性感的舞"},
    {DanceStyle::Tiktok, "tiktok", "TikTok 舞"},
    {DanceStyle::House, "house", "House 舞"},
    {DanceStyle::Hiphop, "hiphop", "嘻哈舞"},
    {DanceStyle::Flamenco, "flamenco", "弗拉明戈"},
    {DanceStyle::Oriental, "oriental", "东方古风舞"},
    {DanceStyle::Indian, "indian", "印度舞"},
    {DanceStyle::Arabic, "arabic", "阿拉伯舞"},
    {DanceStyle::Ballet, "ballet", "芭蕾"},
    {DanceStyle::Jazz, "jazz", "爵士舞"},
    {DanceStyle::Latin, "latin", "拉丁舞"},
    {DanceStyle::Tango, "tango", "探戈"},
    {DanceStyle::Cossack, "cossack", "哥萨克舞"},
    {DanceStyle::Austronesian, "austronesian", "南岛语族的传统舞"},
    {DanceStyle::Indigenous, "indigenous", "原住民的传统舞"},
    {DanceStyle::African, "african", "非洲舞"},
    {DanceStyle::Kpop, "kpop", "韩舞"},
    {DanceStyle::Pole, "pole", "钢管舞"},
    {DanceStyle::Folk, "folk", "民族舞"},
    {DanceStyle::Contemporary, "contemporary", "现代舞"},
    {DanceStyle::Geisha, "geisha", "日本艺伎舞"},
    {DanceStyle::Disco, "disco", "迪斯科"},
    {DanceStyle::Street, "street", "街舞"},
    {DanceStyle::Breaking, "breaking", "霹雳舞"},
    {DanceStyle::Popping, "popping", "机械舞"},
    {DanceStyle::Locking, "locking", "锁舞"},
    {DanceStyle::Waacking, "waacking", "甩手舞"},
    {DanceStyle::Voguing, "voguing", "Voguing"},
    {DanceStyle::Krump, "krump", "狂派舞"},
    {DanceStyle::Shuffle, "shuffle", "曳步舞"},
    {DanceStyle::Hula, "hula", "夏威夷草裙舞"},
    {DanceStyle::Turkish, "turkish", "土耳其舞"},
    {DanceStyle::Taike, "taike", "台客舞"},
    {DanceStyle::Belly, "belly", "埃及肚皮舞"},
});

std::array<UserAction, 3> styled(DanceStyle style, std::optional<std::string> name) {
  return {
      act(UserAction::AskDancing{.style = style, .name = name}),
      act(UserAction::DanceTogether{.style = style, .name = name}),
      act(UserAction::DanceNakedTogether{.style = style, .name = std::move(name)}),
  };
}

} // namespace

TEST_CASE("types::a_habit_action_has_her_take_one_of_the_item") {
  REQUIRE(consumed(act<UserAction::SmokeTogether>()) == took(GivenItem::Cigarette, 1));
  REQUIRE(consumed(act<UserAction::SmokeWeedTogether>()) == took(GivenItem::Herb, 1));
  REQUIRE(consumed(act<UserAction::DrinkTogether>()) == took(GivenItem::Alcohol, 1));
  REQUIRE(consumed(give(GivenItem::Coffee, std::nullopt, 3)) == took(GivenItem::Coffee, 3));
  for (const UserAction& a : std::vector<UserAction>{
           act<UserAction::WalkTogether>(),
           UserAction::sex_together(),
           act<UserAction::Kiss>(),
           act<UserAction::Propose>(),
       }) {
    REQUIRE(consumed(a) == std::nullopt);
  }
}

TEST_CASE("types::sex_together_round_trips_with_and_without_fields") {
  const UserAction plain = UserAction::sex_together();
  Json v = parse(R"({"type": "sex_together"})");
  REQUIRE(sorted_dump(to_value(plain)) == sorted_dump(v));
  REQUIRE(from_value<UserAction>(v) == plain);
  REQUIRE(plain == sex(std::nullopt, std::nullopt, RemainClothing{RemainClothing::Flag{false}},
                       false, true));
  const RemainClothing::Sides sides{
      .active = SideClothing{SideClothing::HalfNaked{}},
      .passive = SideClothing{SideClothing::Custom{"只穿袜子"}},
  };
  const UserAction full = sex("姿势甲", Party::Persona, RemainClothing{sides}, true, true);
  v = parse(R"({
    "type": "sex_together",
    "name": "姿势甲",
    "active": "persona",
    "remain_clothing": {"active": "half_naked", "passive": {"custom": "只穿袜子"}},
    "ignore_orientation": true
  })");
  REQUIRE(sorted_dump(to_value(full)) == sorted_dump(v));
  REQUIRE(from_value<UserAction>(v) == full);
  const Json dressed = parse(R"({"type": "sex_together", "remain_clothing": true})");
  const auto a = from_value<UserAction>(dressed);
  REQUIRE(std::get<UserAction::SexTogether>(a.value).remain_clothing ==
          RemainClothing{RemainClothing::Flag{true}});
  REQUIRE(sorted_dump(to_value(a)) == sorted_dump(dressed));
}

TEST_CASE("types::prompt_trait_round_trips_through_serde") {
  const PromptTrait t{.tag = "nsfw_boost", .text = "be more daring"};
  const std::string json = to_value(t).dump();
  const auto back = from_value<PromptTrait>(parse(json));
  REQUIRE(back == t);
}

TEST_CASE("types::llm_audit_serde_roundtrip_full") {
  std::map<std::string, Json> metadata;
  metadata.emplace("plan", Json("pro"));
  LlmAudit a;
  a.user = "u_abc";
  a.session_id = "conv_xyz";
  a.metadata = std::move(metadata);
  const std::string json = to_value(a).dump();
  const auto back = from_value<LlmAudit>(parse(json));
  REQUIRE(back == a);
}

TEST_CASE("types::llm_audit_serde_roundtrip_empty_yields_all_none") {
  const auto a = from_value<LlmAudit>(parse("{}"));
  REQUIRE(a.user == std::nullopt);
  REQUIRE(a.session_id == std::nullopt);
  REQUIRE(a.metadata == std::nullopt);
}

TEST_CASE("types::image_ref_serializes_snake_case") {
  REQUIRE(to_value(ImageRef::Face) == str("face"));
  REQUIRE(to_value(ImageRef::Previous) == str("previous"));
}

TEST_CASE("types::chat_response_defaults_audit_fields_to_none") {
  ChatResponse r;
  r.reply = "hi";
  REQUIRE(r.usage == std::nullopt);
  REQUIRE(r.generation_id == std::nullopt);
  REQUIRE(r.model == std::nullopt);
}

TEST_CASE("types::is_text_reply_truth_table") {
  REQUIRE(is_text_reply(ActionType::ReplyText));
  REQUIRE(is_text_reply(ActionType::ReplyImage));
  REQUIRE(is_text_reply(ActionType::ReplyTextImage));
  REQUIRE(!is_text_reply(ActionType::Ghost));
  REQUIRE(!is_text_reply(ActionType::Proactive));
}

TEST_CASE("types::user_action_serializes_flat_with_type_tag") {
  const UserAction whisky = give(GivenItem::Alcohol, "威士忌", 2);
  REQUIRE(sorted_dump(to_value(whisky)) ==
          sorted_dump(
              parse(R"({"type": "give", "item": "alcohol", "name": "威士忌", "quantity": 2})")));
  const UserAction nameless = give(GivenItem::Cigarette, std::nullopt, 1);
  REQUIRE(sorted_dump(to_value(nameless)) ==
          sorted_dump(parse(R"({"type": "give", "item": "cigarette", "quantity": 1})")));
  REQUIRE(sorted_dump(to_value(act<UserAction::Kiss>())) ==
          sorted_dump(parse(R"({"type": "kiss"})")));
  REQUIRE(sorted_dump(to_value(UserAction{UserAction::Custom{"捏了捏你的脸"}})) ==
          sorted_dump(parse(R"({"type": "custom", "text": "捏了捏你的脸"})")));
  const auto back = from_value<UserAction>(parse(R"({"type": "lick"})"));
  REQUIRE(back == act<UserAction::Lick>());
  const std::vector<std::pair<UserAction, std::string_view>> cases{
      {act<UserAction::FrenchKiss>(), "french_kiss"},
      {act<UserAction::HugFromBehind>(), "hug_from_behind"},
      {act<UserAction::Tease>(), "tease"},
      {act<UserAction::Pat>(), "pat"},
      {act<UserAction::Wink>(), "wink"},
      {act<UserAction::Blink>(), "blink"},
      {act<UserAction::AskMassage>(), "ask_massage"},
      {UserAction::ask_dancing(), "ask_dancing"},
      {act<UserAction::Photo>(), "photo"},
      {act<UserAction::Bluff>(), "bluff"},
      {act<UserAction::Threaten>(), "threaten"},
      {act<UserAction::Trick>(), "trick"},
      {act<UserAction::Strip>(), "strip"},
  };
  for (const auto& [a, wire] : cases) {
    Json v = Json::object();
    v["type"] = std::string{wire};
    REQUIRE(sorted_dump(to_value(a)) == sorted_dump(v));
    REQUIRE(from_value<UserAction>(v) == a);
  }
}

TEST_CASE("types::gift_action_serde_shape") {
  const UserAction qipao = gift(ItemKind::Clothing, "红色旗袍");
  REQUIRE(sorted_dump(to_value(qipao)) ==
          sorted_dump(parse(R"({"type": "gift", "kind": "clothing", "name": "红色旗袍"})")));
  const auto back =
      from_value<UserAction>(parse(R"({"type": "gift", "kind": "item", "name": "摩托车"})"));
  REQUIRE(back == gift(ItemKind::Item, "摩托车"));
}

TEST_CASE("types::item_kind_round_trips_its_wire_value") {
  for (const ItemKind k : {ItemKind::Item, ItemKind::Clothing}) {
    REQUIRE(ItemKind_parse(as_str(k)) == std::optional{k});
    REQUIRE(to_value(k) == str(as_str(k)));
  }
  REQUIRE(ItemKind_parse("shoes") == std::nullopt);
}

TEST_CASE("types::given_item_keeps_its_wire_values") {
  REQUIRE(to_value(GivenItem::Dessert) == str("dessert"));
  REQUIRE(to_value(GivenItem::Soup) == str("soup"));
  REQUIRE(to_value(GivenItem::Cigarette) == str("cigarette"));
  REQUIRE(to_value(GivenItem::Alcohol) == str("alcohol"));
  REQUIRE(to_value(GivenItem::Medicine) == str("medicine"));
}

TEST_CASE("types::new_given_items_wire_values") {
  const auto items = std::to_array<std::pair<GivenItem, std::string_view>>({
      {GivenItem::Food, "food"},
      {GivenItem::SoftDrink, "soft_drink"},
      {GivenItem::Tea, "tea"},
      {GivenItem::Coffee, "coffee"},
      {GivenItem::Herb, "herb"},
      {GivenItem::Watch, "watch"},
      {GivenItem::Gem, "gem"},
      {GivenItem::Gold, "gold"},
      {GivenItem::Camera, "camera"},
      {GivenItem::Cash, "cash"},
      {GivenItem::Antique, "antique"},
      {GivenItem::Artwork, "artwork"},
      {GivenItem::Handmade, "handmade"},
      {GivenItem::CreditCard, "credit_card"},
      {GivenItem::Flower, "flower"},
      {GivenItem::Cuisine, "cuisine"},
      {GivenItem::Jewelry, "jewelry"},
      {GivenItem::Car, "car"},
      {GivenItem::Motorcycle, "motorcycle"},
      {GivenItem::Boat, "boat"},
      {GivenItem::Horse, "horse"},
      {GivenItem::IceTreat, "ice_treat"},
      {GivenItem::MilkTea, "milk_tea"},
      {GivenItem::Bicycle, "bicycle"},
      {GivenItem::SportsCar, "sports_car"},
      {GivenItem::OffRoadVehicle, "off_road_vehicle"},
      {GivenItem::Truck, "truck"},
      {GivenItem::Necklace, "necklace"},
      {GivenItem::Handbag, "handbag"},
      {GivenItem::Book, "book"},
      {GivenItem::Knife, "knife"},
      {GivenItem::Gun, "gun"},
      {GivenItem::Instrument, "instrument"},
      {GivenItem::Cassette, "cassette"},
      {GivenItem::Cd, "cd"},
      {GivenItem::Vinyl, "vinyl"},
      {GivenItem::Shoes, "shoes"},
  });
  for (const auto& [item, wire] : items) {
    REQUIRE(to_value(item) == str(wire));
    REQUIRE(from_value<GivenItem>(str(wire)) == item);
  }
  const UserAction card = give(GivenItem::CreditCard, std::nullopt, 1);
  REQUIRE(sorted_dump(to_value(card)) ==
          sorted_dump(parse(R"({"type": "give", "item": "credit_card", "quantity": 1})")));
}

TEST_CASE("types::tip_action_serde_shape") {
  const UserAction tip{UserAction::Tip{20.0}};
  REQUIRE(sorted_dump(to_value(tip)) ==
          sorted_dump(parse(R"({"type": "tip", "amount_usd": 20.0})")));
  const auto back = from_value<UserAction>(parse(R"({"type": "tip", "amount_usd": 9.99})"));
  REQUIRE(back == UserAction{UserAction::Tip{9.99}});
}

TEST_CASE("types::action_response_wire_strings") {
  REQUIRE(as_str(ActionResponse::Accept) == "accept");
  REQUIRE(as_str(ActionResponse::Refuse) == "refuse");
  REQUIRE(to_value(ActionResponse::Refuse) == str("refuse"));
  REQUIRE(from_value<ActionResponse>(parse("\"accept\"")) == ActionResponse::Accept);
}

TEST_CASE("types::is_passion_is_exactly_the_five") {
  std::vector<UserAction> passion;
  for (UserAction& a : all_actions()) {
    if (is_passion(a)) {
      passion.push_back(std::move(a));
    }
  }
  const std::vector<UserAction> expected{
      act<UserAction::Touch>(), act<UserAction::Lick>(),       act<UserAction::FrenchKiss>(),
      act<UserAction::Tease>(), act<UserAction::AskMassage>(),
  };
  REQUIRE(passion == expected);
}

TEST_CASE("types::a_stored_ask_for_dance_reads_as_dance_together") {
  const auto read = from_value<UserAction>(parse(R"({"type": "ask_for_dance"})"));
  REQUIRE(read == UserAction::dance_together());
  REQUIRE(sorted_dump(to_value(read)) == sorted_dump(parse(R"({"type": "dance_together"})")));
}

TEST_CASE("types::every_dance_style_has_its_wire_name_and_its_words") {
  for (const auto& [style, wire, words] : DANCE_WORDS) {
    REQUIRE(as_str(style) == wire);
    REQUIRE(DanceStyle_parse(wire) == std::optional{style});
    REQUIRE(to_value(style) == str(wire));
    REQUIRE(zh(style) == std::optional<std::string_view>{words});
    REQUIRE(dance_words(style, std::nullopt) == words);
  }
  REQUIRE(as_str(DanceStyle::Custom) == "custom");
  REQUIRE(DanceStyle_parse("custom") == std::optional{DanceStyle::Custom});
  REQUIRE(zh(DanceStyle::Custom) == std::nullopt);
  REQUIRE(dance_words(DanceStyle::Custom, "机械舞") == "「机械舞」");
  REQUIRE(DanceStyle_parse("waltz") == std::nullopt);
  REQUIRE(DanceStyle_ALL.size() == 37);
  std::vector<std::string_view> names;
  names.reserve(DanceStyle_ALL.size());
  for (const DanceStyle s : DanceStyle_ALL) {
    names.push_back(as_str(s));
  }
  std::ranges::sort(names);
  names.erase(std::ranges::unique(names).begin(), names.end());
  REQUIRE(names.size() == 37);
  for (std::size_t i = 0; i < DANCE_WORDS.size(); ++i) {
    REQUIRE(DanceStyle_ALL[i] == std::get<0>(DANCE_WORDS[i]));
  }
  REQUIRE(DanceStyle_ALL[36] == DanceStyle::Custom);
}

TEST_CASE("types::a_dance_action_serialises_with_and_without_a_style") {
  const auto [ask, together, naked] = styled(DanceStyle::Tango, std::nullopt);
  REQUIRE(sorted_dump(to_value(together)) ==
          sorted_dump(parse(R"({"type": "dance_together", "style": "tango"})")));
  REQUIRE(sorted_dump(to_value(ask)) ==
          sorted_dump(parse(R"({"type": "ask_dancing", "style": "tango"})")));
  REQUIRE(sorted_dump(to_value(naked)) ==
          sorted_dump(parse(R"({"type": "dance_naked_together", "style": "tango"})")));
  const auto custom = styled(DanceStyle::Custom, "机械舞")[0];
  const Json wire = parse(R"({"type": "ask_dancing", "style": "custom", "name": "机械舞"})");
  REQUIRE(sorted_dump(to_value(custom)) == sorted_dump(wire));
  REQUIRE(from_value<UserAction>(wire) == custom);
  const std::vector<std::pair<UserAction, std::string_view>> plains{
      {UserAction::ask_dancing(), "ask_dancing"},
      {UserAction::dance_together(), "dance_together"},
      {UserAction::dance_naked_together(), "dance_naked_together"},
  };
  for (const auto& [plain, type] : plains) {
    Json v = Json::object();
    v["type"] = std::string{type};
    // No style, no key.
    REQUIRE(sorted_dump(to_value(plain)) == sorted_dump(v));
    REQUIRE(from_value<UserAction>(v) == plain);
  }
  // A stored `ask_for_dance` still reads as a dance without a style.
  REQUIRE(from_value<UserAction>(parse(R"({"type": "ask_for_dance"})")) ==
          UserAction::dance_together());
}

TEST_CASE("types::the_words_of_a_dance_action") {
  using Words = std::optional<std::string>;
  const auto [ask, together, naked] = styled(DanceStyle::Tango, std::nullopt);
  for (const UserAction* a : {&ask, &together, &naked}) {
    REQUIRE(dance_words(*a) == Words{"探戈"});
  }
  const auto custom = styled(DanceStyle::Custom, "机械舞")[1];
  REQUIRE(dance_words(custom) == Words{"「机械舞」"});
  for (const UserAction& a : std::vector<UserAction>{
           UserAction::ask_dancing(),
           UserAction::dance_together(),
           UserAction::dance_naked_together(),
           act<UserAction::Kiss>(),
       }) {
    REQUIRE(dance_words(a) == std::nullopt);
  }
  // What the event it places is about: the two that place one.
  REQUIRE(together_text(together) == Words{"探戈"});
  REQUIRE(together_text(naked) == Words{"探戈"});
  REQUIRE(together_text(ask) == std::nullopt);
  REQUIRE(together_text(UserAction::dance_together()) == std::nullopt);
  REQUIRE(together_text(UserAction{UserAction::CustomTogether{"去海边"}}) == Words{"去海边"});
}

TEST_CASE("types::ask_wear_serialises_with_and_without_a_style") {
  const Json bare = parse(R"({"type": "ask_wear"})");
  const Json maid = parse(R"({"type": "ask_wear", "style": "maid"})");
  const Json custom = parse(R"({"type": "ask_wear", "style": "custom", "name": "白衬衫配百褶裙"})");
  const std::vector<std::pair<UserAction, Json>> cases{
      {UserAction::ask_wear(), bare},
      {wearing(WearStyle::Maid, std::nullopt), maid},
      {wearing(WearStyle::Custom, "白衬衫配百褶裙"), custom},
  };
  for (const auto& [action, json] : cases) {
    REQUIRE(sorted_dump(to_value(action)) == sorted_dump(json));
    REQUIRE(from_value<UserAction>(json) == action);
  }
}

TEST_CASE("types::wear_words_quotes_a_custom_name") {
  using Words = std::optional<std::string>;
  REQUIRE(wear_words(WearStyle::Custom, "x") == Words{"「x」"});
  REQUIRE(wear_words(WearStyle::Custom, std::nullopt) == std::nullopt);
  REQUIRE(wear_words(WearStyle::Maid, "x") == Words{"女仆装"});
}

TEST_CASE("types::a_stored_fkk_action_parses_without_the_key") {
  REQUIRE(from_value<UserAction>(parse(R"({"type": "jog_together", "fkk": true})")) ==
          act<UserAction::JogTogether>());
  const auto a = from_value<UserAction>(
      parse(R"({"type": "sex_together", "remain_clothing": true, "fkk": true})"));
  REQUIRE(std::get<UserAction::SexTogether>(a.value).remain_clothing ==
          RemainClothing{RemainClothing::Flag{true}});
  REQUIRE_NOTHROW(from_value<UserAction>(
      parse(R"({"type": "dance_together", "style": "tango", "fkk": true})")));
}

TEST_CASE("types::stored_action_puts_fkk_beside_the_fields") {
  REQUIRE(sorted_dump(stored_action(act<UserAction::JogTogether>(), true)) ==
          sorted_dump(parse(R"({"type": "jog_together", "fkk": true})")));
  REQUIRE(sorted_dump(stored_action(act<UserAction::JogTogether>(), false)) ==
          sorted_dump(parse(R"({"type": "jog_together"})")));
  REQUIRE(stored_fkk(parse(R"({"type": "jog_together", "fkk": true, "response": "accept"})")));
  REQUIRE(!stored_fkk(parse(R"({"type": "jog_together"})")));
}

// The extra checks below pin the JSON surface beyond the ported upstream tests: the wire strings
// written out literally, serde's rejections and its leniencies.

TEST_CASE("types::Party wire string table round-trips") {
  const auto table = std::to_array<std::pair<Party, std::string_view>>({
      {Party::User, "user"},
      {Party::Persona, "persona"},
  });
  check_wire_table(table);
}

TEST_CASE("types::Party rejects an unknown wire string") { check_rejects_unknown<Party>(); }

TEST_CASE("types::DateDuration wire string table round-trips") {
  const auto table = std::to_array<std::pair<DateDuration, std::string_view>>({
      {DateDuration::Short, "short"},
      {DateDuration::Mid, "mid"},
  });
  check_wire_table(table);
}

TEST_CASE("types::DateDuration rejects an unknown wire string") {
  check_rejects_unknown<DateDuration>();
}

TEST_CASE("types::DanceStyle wire string table round-trips") {
  const auto table = std::to_array<std::pair<DanceStyle, std::string_view>>({
      {DanceStyle::Ballroom, "ballroom"},
      {DanceStyle::Courtly, "courtly"},
      {DanceStyle::Sexy, "sexy"},
      {DanceStyle::Tiktok, "tiktok"},
      {DanceStyle::House, "house"},
      {DanceStyle::Hiphop, "hiphop"},
      {DanceStyle::Flamenco, "flamenco"},
      {DanceStyle::Oriental, "oriental"},
      {DanceStyle::Indian, "indian"},
      {DanceStyle::Arabic, "arabic"},
      {DanceStyle::Ballet, "ballet"},
      {DanceStyle::Jazz, "jazz"},
      {DanceStyle::Latin, "latin"},
      {DanceStyle::Tango, "tango"},
      {DanceStyle::Cossack, "cossack"},
      {DanceStyle::Austronesian, "austronesian"},
      {DanceStyle::Indigenous, "indigenous"},
      {DanceStyle::African, "african"},
      {DanceStyle::Kpop, "kpop"},
      {DanceStyle::Pole, "pole"},
      {DanceStyle::Folk, "folk"},
      {DanceStyle::Contemporary, "contemporary"},
      {DanceStyle::Geisha, "geisha"},
      {DanceStyle::Disco, "disco"},
      {DanceStyle::Street, "street"},
      {DanceStyle::Breaking, "breaking"},
      {DanceStyle::Popping, "popping"},
      {DanceStyle::Locking, "locking"},
      {DanceStyle::Waacking, "waacking"},
      {DanceStyle::Voguing, "voguing"},
      {DanceStyle::Krump, "krump"},
      {DanceStyle::Shuffle, "shuffle"},
      {DanceStyle::Hula, "hula"},
      {DanceStyle::Turkish, "turkish"},
      {DanceStyle::Taike, "taike"},
      {DanceStyle::Belly, "belly"},
      {DanceStyle::Custom, "custom"},
  });
  check_wire_table(table);
}

TEST_CASE("types::DanceStyle rejects an unknown wire string") {
  check_rejects_unknown<DanceStyle>();
}

TEST_CASE("types::WearStyle wire string table round-trips") {
  const auto table = std::to_array<std::pair<WearStyle, std::string_view>>({
      {WearStyle::Home, "home"},
      {WearStyle::Casual, "casual"},
      {WearStyle::Sportswear, "sportswear"},
      {WearStyle::WorkUniform, "work_uniform"},
      {WearStyle::Underwear, "underwear"},
      {WearStyle::Lingerie, "lingerie"},
      {WearStyle::Swimsuit, "swimsuit"},
      {WearStyle::Formal, "formal"},
      {WearStyle::Gown, "gown"},
      {WearStyle::Military, "military"},
      {WearStyle::Favorite, "favorite"},
      {WearStyle::Folk, "folk"},
      {WearStyle::Summer, "summer"},
      {WearStyle::Winter, "winter"},
      {WearStyle::Maid, "maid"},
      {WearStyle::Kimono, "kimono"},
      {WearStyle::Qipao, "qipao"},
      {WearStyle::Hawaiian, "hawaiian"},
      {WearStyle::Towel, "towel"},
      {WearStyle::Bathrobe, "bathrobe"},
      {WearStyle::Topless, "topless"},
      {WearStyle::Pajamas, "pajamas"},
      {WearStyle::SexyPajamas, "sexy_pajamas"},
      {WearStyle::Hanfu, "hanfu"},
      {WearStyle::CourtDress, "court_dress"},
      {WearStyle::Yuppie, "yuppie"},
      {WearStyle::Gentleman, "gentleman"},
      {WearStyle::JkUniform, "jk_uniform"},
      {WearStyle::Jersey, "jersey"},
      {WearStyle::Yukata, "yukata"},
      {WearStyle::Leaves, "leaves"},
      {WearStyle::Leaf, "leaf"},
      {WearStyle::Ninja, "ninja"},
      {WearStyle::Samurai, "samurai"},
      {WearStyle::Nurse, "nurse"},
      {WearStyle::Nun, "nun"},
      {WearStyle::Monk, "monk"},
      {WearStyle::NakedApron, "naked_apron"},
      {WearStyle::Custom, "custom"},
  });
  check_wire_table(table);
}

TEST_CASE("types::WearStyle rejects an unknown wire string") { check_rejects_unknown<WearStyle>(); }

TEST_CASE("types::Accessory wire string table round-trips") {
  const auto table = std::to_array<std::pair<Accessory, std::string_view>>({
      {Accessory::Mask, "mask"},
      {Accessory::Necklace, "necklace"},
      {Accessory::Earrings, "earrings"},
      {Accessory::Lipstick, "lipstick"},
      {Accessory::Shoes, "shoes"},
      {Accessory::Socks, "socks"},
      {Accessory::Stockings, "stockings"},
      {Accessory::Hat, "hat"},
      {Accessory::TattooSticker, "tattoo_sticker"},
  });
  check_wire_table(table);
}

TEST_CASE("types::Accessory rejects an unknown wire string") { check_rejects_unknown<Accessory>(); }

TEST_CASE("types::GivenItem wire string table round-trips") {
  const auto table = std::to_array<std::pair<GivenItem, std::string_view>>({
      {GivenItem::Cigarette, "cigarette"},
      {GivenItem::Alcohol, "alcohol"},
      {GivenItem::Medicine, "medicine"},
      {GivenItem::Food, "food"},
      {GivenItem::SoftDrink, "soft_drink"},
      {GivenItem::Tea, "tea"},
      {GivenItem::Coffee, "coffee"},
      {GivenItem::Herb, "herb"},
      {GivenItem::Cuisine, "cuisine"},
      {GivenItem::Dessert, "dessert"},
      {GivenItem::Soup, "soup"},
      {GivenItem::IceTreat, "ice_treat"},
      {GivenItem::MilkTea, "milk_tea"},
      {GivenItem::Watch, "watch"},
      {GivenItem::Gem, "gem"},
      {GivenItem::Gold, "gold"},
      {GivenItem::Camera, "camera"},
      {GivenItem::Cash, "cash"},
      {GivenItem::Antique, "antique"},
      {GivenItem::Artwork, "artwork"},
      {GivenItem::Handmade, "handmade"},
      {GivenItem::CreditCard, "credit_card"},
      {GivenItem::Flower, "flower"},
      {GivenItem::Jewelry, "jewelry"},
      {GivenItem::Car, "car"},
      {GivenItem::Motorcycle, "motorcycle"},
      {GivenItem::Boat, "boat"},
      {GivenItem::Horse, "horse"},
      {GivenItem::Bicycle, "bicycle"},
      {GivenItem::SportsCar, "sports_car"},
      {GivenItem::OffRoadVehicle, "off_road_vehicle"},
      {GivenItem::Truck, "truck"},
      {GivenItem::Necklace, "necklace"},
      {GivenItem::Handbag, "handbag"},
      {GivenItem::Book, "book"},
      {GivenItem::Knife, "knife"},
      {GivenItem::Gun, "gun"},
      {GivenItem::Instrument, "instrument"},
      {GivenItem::Cassette, "cassette"},
      {GivenItem::Cd, "cd"},
      {GivenItem::Vinyl, "vinyl"},
      {GivenItem::Shoes, "shoes"},
  });
  check_wire_table(table);
}

TEST_CASE("types::GivenItem rejects an unknown wire string") { check_rejects_unknown<GivenItem>(); }

TEST_CASE("types::ItemKind wire string table round-trips") {
  const auto table = std::to_array<std::pair<ItemKind, std::string_view>>({
      {ItemKind::Item, "item"},
      {ItemKind::Clothing, "clothing"},
  });
  check_wire_table(table);
}

TEST_CASE("types::ItemKind rejects an unknown wire string") { check_rejects_unknown<ItemKind>(); }

TEST_CASE("types::ActionResponse wire string table round-trips") {
  const auto table = std::to_array<std::pair<ActionResponse, std::string_view>>({
      {ActionResponse::Accept, "accept"},
      {ActionResponse::Refuse, "refuse"},
  });
  check_wire_table(table);
}

TEST_CASE("types::ActionResponse rejects an unknown wire string") {
  check_rejects_unknown<ActionResponse>();
}

TEST_CASE("types::ImageRef wire string table round-trips") {
  const auto table = std::to_array<std::pair<ImageRef, std::string_view>>({
      {ImageRef::Face, "face"},
      {ImageRef::Previous, "previous"},
  });
  check_wire_table(table);
}

TEST_CASE("types::ImageRef rejects an unknown wire string") { check_rejects_unknown<ImageRef>(); }

TEST_CASE("types::ReplyStyle wire string table round-trips") {
  const auto table = std::to_array<std::pair<ReplyStyle, std::string_view>>({
      {ReplyStyle::Warm, "Warm"},
      {ReplyStyle::Neutral, "Neutral"},
      {ReplyStyle::Cold, "Cold"},
      {ReplyStyle::Tsundere, "Tsundere"},
      {ReplyStyle::Excited, "Excited"},
  });
  check_wire_table(table);
}

TEST_CASE("types::ReplyStyle rejects an unknown wire string") {
  check_rejects_unknown<ReplyStyle>();
}

TEST_CASE("types::ReplyMode wire string table round-trips") {
  const auto table = std::to_array<std::pair<ReplyMode, std::string_view>>({
      {ReplyMode::Listen, "listen"},
      {ReplyMode::Follow, "follow"},
      {ReplyMode::Ask, "ask"},
      {ReplyMode::Judge, "judge"},
  });
  check_wire_table(table);
}

TEST_CASE("types::ReplyMode rejects an unknown wire string") { check_rejects_unknown<ReplyMode>(); }

TEST_CASE("types::PromptTrait rejects a missing required field") {
  REQUIRE_NOTHROW(from_value<PromptTrait>(parse(R"({"tag": "t", "text": "x"})")));
  REQUIRE_THROWS_AS(from_value<PromptTrait>(parse(R"({"text": "x"})")), Json::exception);
  REQUIRE_THROWS_AS(from_value<PromptTrait>(parse(R"({"tag": "t", "text": 1})")), Json::exception);
  REQUIRE_THROWS_AS(from_value<PromptTrait>(parse(R"(["t", "x"])")), Json::exception);
}

TEST_CASE("types::LlmAudit reads null as absent and rejects a mistyped field") {
  const auto a = from_value<LlmAudit>(parse(R"({"user": null, "metadata": {"k": [1, "a"]}})"));
  REQUIRE(a.user == std::nullopt);
  REQUIRE(a.metadata.has_value());
  REQUIRE(sorted_dump(to_value(a)) == sorted_dump(parse(R"({"metadata": {"k": [1, "a"]}})")));
  REQUIRE_THROWS_AS(from_value<LlmAudit>(parse(R"({"user": 1})")), Json::exception);
  REQUIRE_THROWS_AS(from_value<LlmAudit>(parse(R"({"metadata": []})")), Json::exception);
}

TEST_CASE("types::QuotedMessage round-trips and omits an absent trigger") {
  const std::string text = R"({
    "message_id": "00000000-0000-0000-0000-000000000000",
    "role": "assistant",
    "content": "那我们礼拜六去看展",
    "sent_at": "1970-01-01T00:00:00Z"
  })";
  const auto q = from_value<QuotedMessage>(parse(text));
  REQUIRE(q.trigger == std::nullopt);
  REQUIRE(q.sent_at == Timestamp{});
  REQUIRE(sorted_dump(to_value(q)) == sorted_dump(parse(text)));
  REQUIRE(to_value(q).dump().find("trigger") == std::string::npos);
  auto with_trigger = q;
  with_trigger.trigger = "周六有空吗";
  REQUIRE(from_value<QuotedMessage>(to_value(with_trigger)) == with_trigger);
}

TEST_CASE("types::QuotedMessage rejects a missing required field") {
  REQUIRE_THROWS_AS(from_value<QuotedMessage>(parse(R"({
    "role": "assistant",
    "content": "x",
    "sent_at": "1970-01-01T00:00:00Z"
  })")),
                    Json::exception);
}

TEST_CASE("types::UserAction wire string table round-trips") {
  const std::vector<UserAction> actions{
      give(GivenItem::Food, std::nullopt, 1),
      act<UserAction::Kiss>(),
      act<UserAction::Hug>(),
      act<UserAction::Touch>(),
      act<UserAction::Lick>(),
      act<UserAction::FrenchKiss>(),
      act<UserAction::HugFromBehind>(),
      act<UserAction::Tease>(),
      act<UserAction::Pat>(),
      act<UserAction::Wink>(),
      act<UserAction::Blink>(),
      act<UserAction::AskMassage>(),
      UserAction::ask_dancing(),
      act<UserAction::Photo>(),
      act<UserAction::Bluff>(),
      act<UserAction::Threaten>(),
      act<UserAction::Trick>(),
      act<UserAction::Strip>(),
      act<UserAction::AskStrip>(),
      UserAction::ask_wear(),
      act(UserAction::AskWearAccessory{Accessory::Necklace}),
      act<UserAction::ShowerTogether>(),
      act<UserAction::BathTogether>(),
      act<UserAction::SaunaTogether>(),
      act<UserAction::ToiletTogether>(),
      act<UserAction::SmokeTogether>(),
      act<UserAction::FallAsleepTogether>(),
      UserAction::sex_together(),
      act<UserAction::WalkTogether>(),
      act<UserAction::SmokeWeedTogether>(),
      act<UserAction::JogTogether>(),
      act<UserAction::YogaTogether>(),
      act<UserAction::StargazeTogether>(),
      act<UserAction::RideHorseTogether>(),
      act<UserAction::StreakTogether>(),
      act<UserAction::DrinkTogether>(),
      act<UserAction::Propose>(),
      act<UserAction::BreakUp>(),
      act<UserAction::HotSpringTogether>(),
      act<UserAction::FightTogether>(),
      act<UserAction::WorkoutTogether>(),
      act<UserAction::SwimTogether>(),
      act<UserAction::ScubaDiveTogether>(),
      act<UserAction::SurfTogether>(),
      act<UserAction::WindsurfTogether>(),
      act<UserAction::CycleTogether>(),
      act<UserAction::HikeTogether>(),
      act<UserAction::SkiTogether>(),
      UserAction::dance_together(),
      act<UserAction::AdventureTogether>(),
      act<UserAction::PlayWithFireTogether>(),
      act<UserAction::SingTogether>(),
      act<UserAction::SkinnyDipTogether>(),
      act<UserAction::FreeDiveTogether>(),
      act<UserAction::SurfNakedTogether>(),
      act<UserAction::CommitCrimeTogether>(),
      act<UserAction::FishTogether>(),
      act<UserAction::RideHorseNakedTogether>(),
      act<UserAction::YogaNakedTogether>(),
      act<UserAction::HikeNakedTogether>(),
      act<UserAction::SkiNakedTogether>(),
      act<UserAction::HotSpringNakedTogether>(),
      UserAction::dance_naked_together(),
      act<UserAction::MassageTogether>(),
      act<UserAction::MassageNakedTogether>(),
      act<UserAction::DiscoTogether>(),
      act<UserAction::RockClimbTogether>(),
      act<UserAction::MushroomTogether>(),
      act<UserAction::SunbatheTogether>(),
      act<UserAction::ViewHouseTogether>(),
      act<UserAction::HotpotTogether>(),
      act<UserAction::HighSpeedRailTogether>(),
      act<UserAction::TreatMeal>(),
      act<UserAction::TreatMilkTea>(),
      act<UserAction::AskTreatMeal>(),
      act<UserAction::AskTreatMilkTea>(),
      act<UserAction::CookTogether>(),
      act<UserAction::SparTogether>(),
      act<UserAction::QuarrelTogether>(),
      act<UserAction::BuyCarTogether>(),
      act<UserAction::CampTogether>(),
      act<UserAction::BbqTogether>(),
      act<UserAction::HuntTogether>(),
      act<UserAction::FarmTogether>(),
      act<UserAction::CatchFishTogether>(),
      act<UserAction::CatchFishNakedTogether>(),
      act<UserAction::SeafoodTogether>(),
      act(UserAction::CustomTogether{"x"}),
      act<UserAction::Challenge>(),
      act<UserAction::Bet>(),
      act<UserAction::PlayMahjong>(),
      act<UserAction::PlayPoker>(),
      act<UserAction::ChallengeCooking>(),
      act(UserAction::Custom{"x"}),
      act(UserAction::Tip{5.0}),
      gift(ItemKind::Item, "x"),
      date(DateDuration::Short, "海边", "看海"),
  };
  constexpr auto wires = std::to_array<std::string_view>({
      "give",
      "kiss",
      "hug",
      "touch",
      "lick",
      "french_kiss",
      "hug_from_behind",
      "tease",
      "pat",
      "wink",
      "blink",
      "ask_massage",
      "ask_dancing",
      "photo",
      "bluff",
      "threaten",
      "trick",
      "strip",
      "ask_strip",
      "ask_wear",
      "ask_wear_accessory",
      "shower_together",
      "bath_together",
      "sauna_together",
      "toilet_together",
      "smoke_together",
      "fall_asleep_together",
      "sex_together",
      "walk_together",
      "smoke_weed_together",
      "jog_together",
      "yoga_together",
      "stargaze_together",
      "ride_horse_together",
      "streak_together",
      "drink_together",
      "propose",
      "break_up",
      "hot_spring_together",
      "fight_together",
      "workout_together",
      "swim_together",
      "scuba_dive_together",
      "surf_together",
      "windsurf_together",
      "cycle_together",
      "hike_together",
      "ski_together",
      "dance_together",
      "adventure_together",
      "play_with_fire_together",
      "sing_together",
      "skinny_dip_together",
      "free_dive_together",
      "surf_naked_together",
      "commit_crime_together",
      "fish_together",
      "ride_horse_naked_together",
      "yoga_naked_together",
      "hike_naked_together",
      "ski_naked_together",
      "hot_spring_naked_together",
      "dance_naked_together",
      "massage_together",
      "massage_naked_together",
      "disco_together",
      "rock_climb_together",
      "mushroom_together",
      "sunbathe_together",
      "view_house_together",
      "hotpot_together",
      "high_speed_rail_together",
      "treat_meal",
      "treat_milk_tea",
      "ask_treat_meal",
      "ask_treat_milk_tea",
      "cook_together",
      "spar_together",
      "quarrel_together",
      "buy_car_together",
      "camp_together",
      "bbq_together",
      "hunt_together",
      "farm_together",
      "catch_fish_together",
      "catch_fish_naked_together",
      "seafood_together",
      "custom_together",
      "challenge",
      "bet",
      "play_mahjong",
      "play_poker",
      "challenge_cooking",
      "custom",
      "tip",
      "gift",
      "date",
  });
  REQUIRE(actions.size() == 97);
  REQUIRE(wires.size() == 97);
  for (std::size_t i = 0; i < actions.size(); ++i) {
    REQUIRE(actions[i].value.index() == i);
    const Json json = to_value(actions[i]);
    REQUIRE(json.at("type") == str(wires[i]));
    REQUIRE(from_value<UserAction>(json) == actions[i]);
  }
}

TEST_CASE("types::UserAction rejects an unknown wire string") {
  REQUIRE_THROWS_AS(from_value<UserAction>(parse(R"({"type": "no_such_variant"})")),
                    Json::exception);
  REQUIRE_THROWS_AS(from_value<UserAction>(parse(R"({"type": 1})")), Json::exception);
  REQUIRE_THROWS_AS(from_value<UserAction>(parse(R"("kiss")")), Json::exception);
}

TEST_CASE("types::UserAction rejects a missing required field") {
  REQUIRE_THROWS_AS(from_value<UserAction>(parse(R"({"item": "food", "quantity": 1})")),
                    Json::exception);
  const std::vector<std::string_view> without_first_field{
      R"({"type": "give", "quantity": 1})",
      R"({"type": "ask_wear_accessory"})",
      R"({"type": "custom_together"})",
      R"({"type": "custom"})",
      R"({"type": "tip"})",
      R"({"type": "gift", "name": "x"})",
      R"({"type": "date", "place": "p", "content": "c"})",
  };
  for (const std::string_view text : without_first_field) {
    REQUIRE_THROWS_AS(from_value<UserAction>(parse(text)), Json::exception);
  }
  // The same objects with the field are accepted.
  REQUIRE_NOTHROW(
      from_value<UserAction>(parse(R"({"type": "give", "item": "food", "quantity": 1})")));
  REQUIRE_NOTHROW(from_value<UserAction>(
      parse(R"({"type": "date", "duration": "short", "place": "p", "content": "c"})")));
}

TEST_CASE("types::UserAction ignores unknown fields and rejects mistyped ones") {
  REQUIRE(from_value<UserAction>(parse(R"({"type": "kiss", "extra": [1, 2]})")) ==
          act<UserAction::Kiss>());
  REQUIRE(from_value<UserAction>(parse(R"({"type": "tip", "amount_usd": 5})")) ==
          UserAction{UserAction::Tip{5.0}});
  REQUIRE(from_value<UserAction>(parse(R"({"type": "give", "item": "food", "quantity": 255})")) ==
          give(GivenItem::Food, std::nullopt, 255));
  for (const std::string_view text : std::vector<std::string_view>{
           R"({"type": "give", "item": "food", "quantity": 256})",
           R"({"type": "give", "item": "food", "quantity": -1})",
           R"({"type": "give", "item": "food", "quantity": 1.0})",
           R"({"type": "give", "item": "food", "quantity": "1"})",
           R"({"type": "give", "item": "nope", "quantity": 1})",
           R"({"type": "give", "item": "food", "name": 1, "quantity": 1})",
           R"({"type": "tip", "amount_usd": "5"})",
           R"({"type": "tip", "amount_usd": true})",
           R"({"type": "sex_together", "protection": "yes"})",
           R"({"type": "sex_together", "active": "nobody"})",
           R"({"type": "sex_together", "remain_clothing": "dressed"})",
           R"({"type": "sex_together", "remain_clothing": {"active": "dressed"}})",
       }) {
    REQUIRE_THROWS_AS(from_value<UserAction>(parse(text)), Json::exception);
  }
}

TEST_CASE("types::SexTogether keeps its defaults and omits them on output") {
  const auto a = std::get<UserAction::SexTogether>(
      from_value<UserAction>(parse(R"({"type": "sex_together", "name": null})")).value);
  REQUIRE(a.name == std::nullopt);
  REQUIRE(a.active == std::nullopt);
  REQUIRE(is_default(a.remain_clothing));
  REQUIRE(!a.ignore_orientation);
  REQUIRE(a.protection);
  const UserAction off =
      sex(std::nullopt, Party::User, RemainClothing{RemainClothing::Flag{true}}, true, false);
  const Json wire = parse(R"({
    "type": "sex_together",
    "active": "user",
    "remain_clothing": true,
    "ignore_orientation": true,
    "protection": false
  })");
  REQUIRE(sorted_dump(to_value(off)) == sorted_dump(wire));
  REQUIRE(from_value<UserAction>(wire) == off);
  REQUIRE(from_value<UserAction>(parse(R"({"type": "sex_together", "protection": true})")) ==
          UserAction::sex_together());
}

TEST_CASE("types::SideClothing and RemainClothing read the serde shapes") {
  REQUIRE(from_value<SideClothing>(str("full_naked")) == SideClothing{SideClothing::FullNaked{}});
  REQUIRE(from_value<SideClothing>(parse(R"({"half_naked": null})")) ==
          SideClothing{SideClothing::HalfNaked{}});
  REQUIRE(from_value<SideClothing>(parse(R"({"custom": "x"})")) ==
          SideClothing{SideClothing::Custom{"x"}});
  REQUIRE(to_value(SideClothing{SideClothing::FullNaked{}}) == str("full_naked"));
  REQUIRE(to_value(SideClothing{SideClothing::Custom{"x"}}) == parse(R"({"custom": "x"})"));
  for (const std::string_view text : std::vector<std::string_view>{
           R"("custom")",
           R"("no_such_variant")",
           R"({})",
           R"({"full_naked": null, "half_naked": null})",
           R"({"full_naked": 1})",
           R"({"custom": 1})",
           R"({"no_such_variant": null})",
           R"(1)",
       }) {
    REQUIRE_THROWS_AS(from_value<SideClothing>(parse(text)), Json::exception);
  }
  REQUIRE(from_value<RemainClothing>(parse("false")) == RemainClothing{});
  REQUIRE(from_value<RemainClothing>(parse("true")) == RemainClothing{RemainClothing::Flag{true}});
  REQUIRE(from_value<RemainClothing>(parse("{}")) == RemainClothing{RemainClothing::Sides{}});
  REQUIRE(to_value(RemainClothing{RemainClothing::Sides{}}) == parse("{}"));
  REQUIRE(is_default(RemainClothing{}));
  REQUIRE(!is_default(RemainClothing{RemainClothing::Flag{true}}));
  REQUIRE(!is_default(RemainClothing{RemainClothing::Sides{}}));
  for (const std::string_view text : std::vector<std::string_view>{
           R"("false")",
           R"(null)",
           R"(1)",
           R"({"passive": "no_such_variant"})",
       }) {
    REQUIRE_THROWS_AS(from_value<RemainClothing>(parse(text)), Json::exception);
  }
}

TEST_CASE("types::TurnNudges serialises its three flags") {
  TurnNudges nudges;
  REQUIRE(sorted_dump(to_value(nudges)) ==
          sorted_dump(parse(R"({"affirm": false, "share_slice": false, "open_question": false})")));
  nudges.share_slice = true;
  REQUIRE(to_value(nudges).dump() ==
          R"({"affirm":false,"share_slice":true,"open_question":false})");
}

TEST_CASE("types::the associated lists and parsers agree with their enums") {
  REQUIRE(WearStyle_ALL.size() == 39);
  REQUIRE(WearStyle_ALL.back() == WearStyle::Custom);
  REQUIRE(Accessory_ALL.size() == 9);
  for (const WearStyle s : WearStyle_ALL) {
    REQUIRE(WearStyle_parse(as_str(s)) == std::optional{s});
    REQUIRE(to_value(s) == str(as_str(s)));
  }
  for (const Accessory a : Accessory_ALL) {
    REQUIRE(Accessory_parse(as_str(a)) == std::optional{a});
    REQUIRE(to_value(a) == str(as_str(a)));
  }
  for (const DateDuration d : {DateDuration::Short, DateDuration::Mid}) {
    REQUIRE(DateDuration_parse(as_str(d)) == std::optional{d});
    REQUIRE(to_value(d) == str(as_str(d)));
  }
  REQUIRE(DateDuration_parse("long") == std::nullopt);
  REQUIRE(hours(DateDuration::Short) == 1);
  REQUIRE(hours(DateDuration::Mid) == 4);
  REQUIRE(WearStyle_parse("tango") == std::nullopt);
  REQUIRE(Accessory_parse("scarf") == std::nullopt);
  for (const ReplyMode m :
       {ReplyMode::Listen, ReplyMode::Follow, ReplyMode::Ask, ReplyMode::Judge}) {
    REQUIRE(to_value(m) == str(as_str(m)));
  }
}

TEST_CASE("types::WearStyle has its words") {
  const auto table = std::to_array<std::pair<WearStyle, std::optional<std::string_view>>>({
      {WearStyle::Home, std::optional<std::string_view>{"家居服"}},
      {WearStyle::Casual, std::optional<std::string_view>{"休闲服"}},
      {WearStyle::Sportswear, std::optional<std::string_view>{"运动服"}},
      {WearStyle::WorkUniform, std::optional<std::string_view>{"工作制服"}},
      {WearStyle::Underwear, std::optional<std::string_view>{"内衣"}},
      {WearStyle::Lingerie, std::optional<std::string_view>{"性感内衣"}},
      {WearStyle::Swimsuit, std::optional<std::string_view>{"泳衣"}},
      {WearStyle::Formal, std::optional<std::string_view>{"正装"}},
      {WearStyle::Gown, std::optional<std::string_view>{"礼服"}},
      {WearStyle::Military, std::optional<std::string_view>{"军服"}},
      {WearStyle::Favorite, std::optional<std::string_view>{"你最喜欢的那身衣服"}},
      {WearStyle::Folk, std::optional<std::string_view>{"民族服装"}},
      {WearStyle::Summer, std::optional<std::string_view>{"夏装（热裤、短裤这类）"}},
      {WearStyle::Winter, std::optional<std::string_view>{"冬装"}},
      {WearStyle::Maid, std::optional<std::string_view>{"女仆装"}},
      {WearStyle::Kimono, std::optional<std::string_view>{"和服"}},
      {WearStyle::Qipao, std::optional<std::string_view>{"旗袍"}},
      {WearStyle::Hawaiian, std::optional<std::string_view>{"夏威夷衫"}},
      {WearStyle::Towel, std::optional<std::string_view>{"浴巾"}},
      {WearStyle::Bathrobe, std::optional<std::string_view>{"浴袍"}},
      {WearStyle::Topless, std::optional<std::string_view>{"上空"}},
      {WearStyle::Pajamas, std::optional<std::string_view>{"睡衣"}},
      {WearStyle::SexyPajamas, std::optional<std::string_view>{"性感睡衣"}},
      {WearStyle::Hanfu, std::optional<std::string_view>{"汉服"}},
      {WearStyle::CourtDress, std::optional<std::string_view>{"西式宫廷服"}},
      {WearStyle::Yuppie, std::optional<std::string_view>{"雅痞装"}},
      {WearStyle::Gentleman, std::optional<std::string_view>{"绅士服"}},
      {WearStyle::JkUniform, std::optional<std::string_view>{"日式校服（JK 制服）"}},
      {WearStyle::Jersey, std::optional<std::string_view>{"球衣"}},
      {WearStyle::Yukata, std::optional<std::string_view>{"日式浴衣"}},
      {WearStyle::Leaves, std::optional<std::string_view>{"树叶做的衣服"}},
      {WearStyle::Leaf, std::optional<std::string_view>{"几片树叶"}},
      {WearStyle::Ninja, std::optional<std::string_view>{"忍者服"}},
      {WearStyle::Samurai, std::optional<std::string_view>{"日本武士服"}},
      {WearStyle::Nurse, std::optional<std::string_view>{"护士服"}},
      {WearStyle::Nun, std::optional<std::string_view>{"修女服"}},
      {WearStyle::Monk, std::optional<std::string_view>{"和尚服"}},
      {WearStyle::NakedApron, std::optional<std::string_view>{"裸体围裙"}},
      {WearStyle::Custom, std::nullopt},
  });
  REQUIRE(WearStyle_ALL.size() == table.size());
  for (std::size_t i = 0; i < table.size(); ++i) {
    const auto& [style, words] = table[i];
    REQUIRE(WearStyle_ALL[i] == style);
    REQUIRE(zh(style) == words);
  }
}

TEST_CASE("types::Accessory has its words") {
  using Row = std::tuple<Accessory, std::string_view, std::string_view, std::string_view,
                         std::string_view, std::string_view>;
  const auto table = std::to_array<Row>({
      {Accessory::Mask, "mask", "口罩", "戴着口罩", "戴上", "不戴"},
      {Accessory::Necklace, "necklace", "项链", "戴着项链", "戴上", "不戴"},
      {Accessory::Earrings, "earrings", "耳环", "戴着耳环", "戴上", "不戴"},
      {Accessory::Lipstick, "lipstick", "口红", "涂着口红", "涂上", "不涂"},
      {Accessory::Shoes, "shoes", "鞋子", "穿着鞋子", "穿上", "不穿"},
      {Accessory::Socks, "socks", "袜子", "穿着袜子", "穿上", "不穿"},
      {Accessory::Stockings, "stockings", "丝袜", "穿着丝袜", "穿上", "不穿"},
      {Accessory::Hat, "hat", "帽子", "戴着帽子", "戴上", "不戴"},
      {Accessory::TattooSticker, "tattoo_sticker", "纹身贴纸", "贴着纹身贴纸", "贴上", "不贴"},
  });
  REQUIRE(Accessory_ALL.size() == table.size());
  for (std::size_t i = 0; i < table.size(); ++i) {
    const auto& [accessory, wire, words, wearing_it, verb_of, refusal_of] = table[i];
    REQUIRE(Accessory_ALL[i] == accessory);
    REQUIRE(as_str(accessory) == wire);
    REQUIRE(zh(accessory) == words);
    REQUIRE(worn(accessory) == wearing_it);
    REQUIRE(verb(accessory) == verb_of);
    REQUIRE(refusal(accessory) == refusal_of);
  }
}

TEST_CASE("types::ActionType says which actions reply with text and which promise a picture") {
  using Row = std::tuple<ActionType, bool, bool, bool>;
  const auto table = std::to_array<Row>({
      {ActionType::ReplyText, true, false, true},
      {ActionType::Ghost, false, false, false},
      {ActionType::ReplyImage, true, true, false},
      {ActionType::ReplyTextImage, true, true, true},
      {ActionType::ProductQa, false, false, false},
      {ActionType::Proactive, false, false, false},
  });
  for (const auto& [type, text_reply, promises, bears] : table) {
    REQUIRE(is_text_reply(type) == text_reply);
    REQUIRE(promises_image(type) == promises);
    REQUIRE(bears_text(type) == bears);
  }
}

TEST_CASE("types::ConversationSignals and ChatResponse start empty") {
  const ConversationSignals signals;
  REQUIRE(signals.message_count == 0);
  REQUIRE(signals.hours_since_last_message == 0.0);
  REQUIRE(signals.ghost_streak == 0);
  REQUIRE(signals.hours_since_last_ghost == std::nullopt);
  const ChatResponse response;
  REQUIRE(response.reply.empty());
}
