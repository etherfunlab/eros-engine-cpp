// SPDX-License-Identifier: MIT
#include "eros/core/events.hpp"
#include "eros/core/json.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/uuid.hpp"
#include "support/sorted_dump.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

using namespace eros::core;

namespace {

using Consumed = std::optional<std::pair<GivenItem, std::uint8_t>>;

// Whether `wear` takes an argument of the value category `Source`: the name it returns views the
// action's own text, so a temporary action must be refused.
template <class Source>
constexpr bool kWearTakes = requires(Source&& source) { wear(std::forward<Source>(source)); };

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

// The bytes serde_json prints for `text` read as a `T`.
template <class T> std::string round_trip(std::string_view text) {
  return to_value(from_value<T>(parse(text))).dump();
}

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

using Text = std::optional<std::string>;

Uuid uuid_of(std::string_view text) {
  const auto parsed = Uuid::parse(text);
  if (!parsed) {
    throw std::logic_error("not a uuid");
  }
  return *parsed;
}

constexpr std::string_view LEGACY_USER_MESSAGE =
    R"({"UserMessage":{"content":"hi","message_id":"00000000-0000-0000-0000-000000000001"}})";

const Event::UserMessage& user_message(const Event& ev) {
  const auto* message = std::get_if<Event::UserMessage>(&ev.value);
  if (message == nullptr) {
    throw std::logic_error("expected UserMessage");
  }
  return *message;
}

template <class V> bool holds(const UserAction& a) { return std::holds_alternative<V>(a.value); }

template <class R, class T> bool contains(const R& range, const T& value) {
  return std::ranges::find(range, value) != std::ranges::end(range);
}

// `{"type": wire}`.
Json typed(std::string_view wire) {
  Json v = Json::object();
  v["type"] = std::string{wire};
  return v;
}

// An action without a field travels as `{"type": wire}` and reads back as itself.
void check_wire(const UserAction& a, std::string_view wire) {
  REQUIRE(sorted_dump(to_value(a)) == sorted_dump(typed(wire)));
  REQUIRE(from_value<UserAction>(typed(wire)) == a);
}

// Whether a refusal of `a` drops exactly the lines `want`, in order.
bool refuses(const UserAction& a, std::initializer_list<AffinityLine> want) {
  return std::ranges::equal(refusal_lines(a), want);
}

template <std::ranges::input_range R> bool refuses(const UserAction& a, const R& want) {
  return std::ranges::equal(refusal_lines(a), want);
}

std::array<UserAction, 3> styled(DanceStyle style, std::optional<std::string> name) {
  return {
      act(UserAction::AskDancing{.style = style, .name = name}),
      act(UserAction::DanceTogether{.style = style, .name = name}),
      act(UserAction::DanceNakedTogether{.style = style, .name = std::move(name)}),
  };
}

std::vector<UserAction> nude_actions() {
  return {
      act<UserAction::CatchFishNakedTogether>(), act<UserAction::FreeDiveTogether>(),
      act<UserAction::SurfNakedTogether>(),      act<UserAction::SkiNakedTogether>(),
      UserAction::dance_naked_together(),        act<UserAction::MassageNakedTogether>(),
      act<UserAction::ShowerTogether>(),         act<UserAction::BathTogether>(),
      act<UserAction::StreakTogether>(),         act<UserAction::SkinnyDipTogether>(),
      act<UserAction::RideHorseNakedTogether>(), act<UserAction::YogaNakedTogether>(),
      act<UserAction::HikeNakedTogether>(),      act<UserAction::HotSpringNakedTogether>(),
  };
}

std::vector<UserAction> thrill_actions() {
  return {
      act<UserAction::AdventureTogether>(),    act<UserAction::CommitCrimeTogether>(),
      act<UserAction::PlayWithFireTogether>(), act<UserAction::FightTogether>(),
      act<UserAction::ToiletTogether>(),       act<UserAction::SmokeWeedTogether>(),
      act<UserAction::ScubaDiveTogether>(),    act<UserAction::SurfTogether>(),
      act<UserAction::WindsurfTogether>(),     act<UserAction::SkiTogether>(),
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
  std::map<std::string, Value> metadata;
  metadata.emplace("plan", Value("pro"));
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
  REQUIRE(stored_action(act<UserAction::JogTogether>(), true).dump() ==
          Value::parse(R"({"type": "jog_together", "fkk": true})").dump());
  REQUIRE(stored_action(act<UserAction::JogTogether>(), false).dump() ==
          Value::parse(R"({"type": "jog_together"})").dump());
  REQUIRE(
      stored_fkk(Value::parse(R"({"type": "jog_together", "fkk": true, "response": "accept"})")));
  REQUIRE(!stored_fkk(Value::parse(R"({"type": "jog_together"})")));
}

TEST_CASE("types::stored_action is a serde_json::Value, so its keys come out in byte order") {
  REQUIRE(stored_action(give(GivenItem::Food, std::nullopt, 1), true).dump() ==
          R"({"fkk":true,"item":"food","quantity":1,"type":"give"})");
  REQUIRE(stored_action(act<UserAction::JogTogether>(), true).dump() ==
          R"({"fkk":true,"type":"jog_together"})");
  REQUIRE(stored_action(sex("x", std::nullopt, RemainClothing(), false, false), true).dump() ==
          R"({"fkk":true,"name":"x","protection":false,"type":"sex_together"})");
  REQUIRE(stored_action(give(GivenItem::Food, std::nullopt, 1), false).dump() ==
          R"({"item":"food","quantity":1,"type":"give"})");
}

TEST_CASE("types::LlmAudit metadata is a serde_json::Map, sorted at every depth and compared "
          "without key order") {
  const auto audit = from_value<LlmAudit>(parse(R"({
    "user": "u", "session_id": "s",
    "metadata": {"b": {"z": 1, "a": 2}, "a": [1, {"y": 1, "x": 2}]}
  })"));
  REQUIRE(to_value(audit).dump() ==
          R"({"user":"u","session_id":"s","metadata":{"a":[1,{"x":2,"y":1}],"b":{"a":2,"z":1}}})");
  const auto reordered = from_value<LlmAudit>(parse(R"({
    "user": "u", "session_id": "s",
    "metadata": {"a": [1, {"x": 2, "y": 1}], "b": {"a": 2, "z": 1}}
  })"));
  REQUIRE(audit == reordered);
  const auto other = from_value<LlmAudit>(parse(R"({
    "user": "u", "session_id": "s",
    "metadata": {"a": [1, {"x": 2, "y": 2}], "b": {"a": 2, "z": 1}}
  })"));
  REQUIRE(audit != other);
}

TEST_CASE("types::nine_actions_speak_emotionally") {
  const std::vector<UserAction> every{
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
      act<UserAction::ShowerTogether>(),
      act<UserAction::BathTogether>(),
      act<UserAction::SaunaTogether>(),
      act(UserAction::Custom{"x"}),
      act(UserAction::Tip{5.0}),
      gift(ItemKind::Item, "x"),
  };
  std::vector<UserAction> listed;
  for (const UserAction& a : every) {
    if (speaks_emotionally(a)) {
      listed.push_back(a);
    }
  }
  const std::vector<UserAction> expected{
      act<UserAction::Touch>(),          act<UserAction::FrenchKiss>(),
      act<UserAction::HugFromBehind>(),  act<UserAction::Tease>(),
      act<UserAction::Threaten>(),       act<UserAction::Strip>(),
      act<UserAction::ShowerTogether>(), act<UserAction::BathTogether>(),
      act(UserAction::Tip{5.0}),
  };
  REQUIRE(listed == expected);
}

TEST_CASE("types::the_together_actions_name_their_events") {
  using Row = std::tuple<UserAction, std::string_view, EventKind>;
  const std::vector<Row> rows{
      {act<UserAction::ShowerTogether>(), "shower_together", EventKind::ShoweringTogether},
      {act<UserAction::BathTogether>(), "bath_together", EventKind::BathingTogether},
      {act<UserAction::SaunaTogether>(), "sauna_together", EventKind::SaunaTogether},
      {act<UserAction::ToiletTogether>(), "toilet_together", EventKind::UsingToiletTogether},
      {act<UserAction::SmokeTogether>(), "smoke_together", EventKind::SmokingTogether},
      {act<UserAction::FallAsleepTogether>(), "fall_asleep_together", EventKind::AsleepTogether},
      {UserAction::sex_together(), "sex_together", EventKind::HavingSexTogether},
      {act<UserAction::WalkTogether>(), "walk_together", EventKind::WalkingTogether},
      {act<UserAction::SmokeWeedTogether>(), "smoke_weed_together", EventKind::SmokingWeedTogether},
      {act<UserAction::JogTogether>(), "jog_together", EventKind::JoggingTogether},
      {act<UserAction::YogaTogether>(), "yoga_together", EventKind::YogaTogether},
      {act<UserAction::StargazeTogether>(), "stargaze_together", EventKind::StargazingTogether},
      {act<UserAction::RideHorseTogether>(), "ride_horse_together", EventKind::HorseRidingTogether},
      {act<UserAction::StreakTogether>(), "streak_together", EventKind::StreakingTogether},
      {act<UserAction::DrinkTogether>(), "drink_together", EventKind::DrinkingTogether},
  };
  for (const auto& [a, wire, kind] : rows) {
    check_wire(a, wire);
    REQUIRE(together_kind(a) == std::optional{kind});
    if (holds<UserAction::JogTogether>(a) || holds<UserAction::RideHorseTogether>(a)) {
      REQUIRE(refuses(a, {AffinityLine::Bond}));
    } else if (holds<UserAction::ToiletTogether>(a) || holds<UserAction::SmokeWeedTogether>(a)) {
      REQUIRE(refuses(a, {AffinityLine::Bond}));
    } else if (holds<UserAction::StreakTogether>(a)) {
      REQUIRE(refuses(a, {AffinityLine::Bond, AffinityLine::Chemistry}));
    } else {
      REQUIRE(refuses(a, {AffinityLine::Chemistry}));
    }
  }
  for (const UserAction& a : std::vector<UserAction>{
           act<UserAction::Kiss>(),
           act<UserAction::Strip>(),
           UserAction::ask_dancing(),
           act<UserAction::Photo>(),
           act(UserAction::Custom{"x"}),
           date(DateDuration::Short, "海边", "看海"),
       }) {
    REQUIRE(together_kind(a) == std::nullopt);
  }
}

TEST_CASE("types::sex_streaking_and_a_proposal_speak_emotionally") {
  for (const UserAction& a : std::vector<UserAction>{
           UserAction::sex_together(),
           act<UserAction::StreakTogether>(),
           act<UserAction::Propose>(),
       }) {
    REQUIRE(speaks_emotionally(a));
  }
  for (const UserAction& a : std::vector<UserAction>{
           act<UserAction::ToiletTogether>(),
           act<UserAction::SmokeTogether>(),
           act<UserAction::FallAsleepTogether>(),
           act<UserAction::WalkTogether>(),
           act<UserAction::SmokeWeedTogether>(),
           act<UserAction::JogTogether>(),
           act<UserAction::YogaTogether>(),
           act<UserAction::StargazeTogether>(),
           act<UserAction::RideHorseTogether>(),
           act<UserAction::DrinkTogether>(),
       }) {
    REQUIRE(!speaks_emotionally(a));
  }
}

TEST_CASE("types::hot_spring_and_fight_together_name_their_events") {
  using Row = std::tuple<UserAction, std::string_view, EventKind>;
  const std::vector<Row> rows{
      {act<UserAction::HotSpringTogether>(), "hot_spring_together", EventKind::HotSpringTogether},
      {act<UserAction::FightTogether>(), "fight_together", EventKind::FightingTogether},
  };
  for (const auto& [a, wire, kind] : rows) {
    check_wire(a, wire);
    REQUIRE(together_kind(a) == std::optional{kind});
    // A fight is a thrill action.
    if (a == act<UserAction::FightTogether>()) {
      REQUIRE(refuses(a, {AffinityLine::Bond}));
    } else {
      REQUIRE(refuses(a, {AffinityLine::Chemistry}));
    }
    REQUIRE(!speaks_emotionally(a));
  }
}

TEST_CASE("types::workout_swim_cycle_and_hike_together_name_their_events") {
  using Row = std::tuple<UserAction, std::string_view, EventKind>;
  const std::vector<Row> rows{
      {act<UserAction::WorkoutTogether>(), "workout_together", EventKind::WorkingOutTogether},
      {act<UserAction::SwimTogether>(), "swim_together", EventKind::SwimmingTogether},
      {act<UserAction::CycleTogether>(), "cycle_together", EventKind::CyclingTogether},
      {act<UserAction::HikeTogether>(), "hike_together", EventKind::HikingTogether},
  };
  for (const auto& [a, wire, kind] : rows) {
    check_wire(a, wire);
    REQUIRE(together_kind(a) == std::optional{kind});
    if (holds<UserAction::CycleTogether>(a) || holds<UserAction::HikeTogether>(a)) {
      REQUIRE(refuses(a, {AffinityLine::Bond}));
    } else {
      REQUIRE(refuses(a, {AffinityLine::Chemistry}));
    }
    REQUIRE(!speaks_emotionally(a));
    REQUIRE(consumed(a) == std::nullopt);
    REQUIRE(status_ask(a) == std::nullopt);
  }
}

TEST_CASE("types::six_more_together_actions_name_their_events") {
  using enum EventKind;
  using Row = std::tuple<UserAction, std::string_view, EventKind>;
  const std::vector<Row> rows{
      {UserAction::dance_together(), "dance_together", DancingTogether},
      {act<UserAction::AdventureTogether>(), "adventure_together", AdventuringTogether},
      {act<UserAction::PlayWithFireTogether>(), "play_with_fire_together", PlayingWithFireTogether},
      {act<UserAction::SingTogether>(), "sing_together", SingingTogether},
      {act<UserAction::SkinnyDipTogether>(), "skinny_dip_together", SkinnyDippingTogether},
      {act<UserAction::CommitCrimeTogether>(), "commit_crime_together", CommittingCrimeTogether},
  };
  for (const auto& [a, wire, kind] : rows) {
    check_wire(a, wire);
    REQUIRE(together_kind(a) == std::optional{kind});
    REQUIRE(consumed(a) == std::nullopt);
    REQUIRE(status_ask(a) == std::nullopt);
  }
}

TEST_CASE("types::custom_together_carries_its_text") {
  const UserAction a{UserAction::CustomTogether{"去海边放烟花"}};
  const Json v = parse(R"({"type": "custom_together", "text": "去海边放烟花"})");
  REQUIRE(sorted_dump(to_value(a)) == sorted_dump(v));
  REQUIRE(from_value<UserAction>(v) == a);
  REQUIRE(together_kind(a) == std::optional{EventKind::CustomTogether});
  REQUIRE(together_text(a) == Text{"去海边放烟花"});
  REQUIRE(together_group(a) == std::optional{ActionGroup::General});
  REQUIRE(!speaks_emotionally(a));
  REQUIRE(refuses(a, {AffinityLine::Chemistry}));
  REQUIRE(consumed(a) == std::nullopt);
  REQUIRE(status_ask(a) == std::nullopt);
  // No other action carries text for a together event.
  for (const UserAction& other : all_actions()) {
    if (!holds<UserAction::CustomTogether>(other)) {
      REQUIRE(together_text(other) == std::nullopt);
    }
  }
}

TEST_CASE("types::only_skinny_dip_of_the_six_speaks_emotionally_and_only_crime_drops_bond") {
  REQUIRE(speaks_emotionally(act<UserAction::SkinnyDipTogether>()));
  for (const UserAction& a : std::vector<UserAction>{
           UserAction::dance_together(),
           act<UserAction::AdventureTogether>(),
           act<UserAction::PlayWithFireTogether>(),
           act<UserAction::SingTogether>(),
           act<UserAction::CommitCrimeTogether>(),
       }) {
    REQUIRE(!speaks_emotionally(a));
  }
  REQUIRE(refuses(act<UserAction::CommitCrimeTogether>(), {AffinityLine::Bond}));
  REQUIRE(refuses(act<UserAction::SkinnyDipTogether>(), {AffinityLine::Chemistry}));
  REQUIRE(refuses(act<UserAction::SingTogether>(), {AffinityLine::Chemistry}));
}

TEST_CASE("types::outdoor_together_refusals_drop_bond") {
  for (const UserAction& a : std::vector<UserAction>{
           act<UserAction::JogTogether>(),
           act<UserAction::HikeTogether>(),
           act<UserAction::FishTogether>(),
           act<UserAction::CycleTogether>(),
           act<UserAction::RideHorseTogether>(),
       }) {
    REQUIRE(refuses(a, {AffinityLine::Bond}));
  }
  for (const UserAction& a : std::vector<UserAction>{
           act<UserAction::WalkTogether>(),
           act<UserAction::SwimTogether>(),
           act<UserAction::WorkoutTogether>(),
           act<UserAction::YogaTogether>(),
           act<UserAction::StargazeTogether>(),
           UserAction::dance_together(),
           act<UserAction::SingTogether>(),
       }) {
    REQUIRE(refuses(a, {AffinityLine::Chemistry}));
  }
}

TEST_CASE("types::refusal_lines_by_group_and_counterpart") {
  const std::vector<UserAction> outdoor{
      act<UserAction::JogTogether>(),   act<UserAction::HikeTogether>(),
      act<UserAction::SkiTogether>(),   act<UserAction::FishTogether>(),
      act<UserAction::CycleTogether>(), act<UserAction::RideHorseTogether>(),
      act<UserAction::FarmTogether>(),  act<UserAction::CatchFishTogether>(),
  };
  const std::vector<UserAction> both{
      act<UserAction::StreakTogether>(),         act<UserAction::HikeNakedTogether>(),
      act<UserAction::SkiNakedTogether>(),       act<UserAction::RideHorseNakedTogether>(),
      act<UserAction::CatchFishNakedTogether>(),
  };
  for (const UserAction& a : all_actions()) {
    if (!together_kind(a)) {
      continue;
    }
    if (contains(both, a)) {
      REQUIRE(refuses(a, {AffinityLine::Bond, AffinityLine::Chemistry}));
    } else if (contains(outdoor, a) || contains(thrill_actions(), a)) {
      REQUIRE(refuses(a, {AffinityLine::Bond}));
    } else {
      REQUIRE(refuses(a, {AffinityLine::Chemistry}));
    }
  }
  for (const UserAction& a : std::vector<UserAction>{
           act<UserAction::SkinnyDipTogether>(),
           act<UserAction::YogaNakedTogether>(),
           act<UserAction::HotSpringNakedTogether>(),
           act<UserAction::ShowerTogether>(),
           act<UserAction::BathTogether>(),
           UserAction::sex_together(),
       }) {
    REQUIRE(refuses(a, {AffinityLine::Chemistry}));
  }
}

TEST_CASE("types::the_moved_actions_drop_bond_on_refusal") {
  for (const UserAction& a : std::vector<UserAction>{
           act<UserAction::ToiletTogether>(),
           act<UserAction::SmokeWeedTogether>(),
           act<UserAction::ScubaDiveTogether>(),
           act<UserAction::SurfTogether>(),
           act<UserAction::WindsurfTogether>(),
           act<UserAction::SkiTogether>(),
       }) {
    REQUIRE(refuses(a, {AffinityLine::Bond}));
  }
  REQUIRE(
      refuses(act<UserAction::SkiNakedTogether>(), {AffinityLine::Bond, AffinityLine::Chemistry}));
}

TEST_CASE("types::fish_together_names_its_event") {
  const UserAction a = act<UserAction::FishTogether>();
  check_wire(a, "fish_together");
  REQUIRE(together_kind(a) == std::optional{EventKind::FishingTogether});
  REQUIRE(consumed(a) == std::nullopt);
  REQUIRE(status_ask(a) == std::nullopt);
  REQUIRE(together_text(a) == std::nullopt);
  REQUIRE(!speaks_emotionally(a));
  REQUIRE(together_group(a) == std::optional{ActionGroup::General});
}

TEST_CASE("types::ride_horse_naked_together_is_nude_and_emotional") {
  const UserAction a = act<UserAction::RideHorseNakedTogether>();
  check_wire(a, "ride_horse_naked_together");
  REQUIRE(together_kind(a) == std::optional{EventKind::NakedHorseRidingTogether});
  REQUIRE(together_group(a) == std::optional{ActionGroup::Nude});
  REQUIRE(speaks_emotionally(a));
  REQUIRE(refuses(a, {AffinityLine::Bond, AffinityLine::Chemistry}));
  REQUIRE(consumed(a) == std::nullopt);
  REQUIRE(status_ask(a) == std::nullopt);
  REQUIRE(together_text(a) == std::nullopt);
}

TEST_CASE("types::sex_together_protection_is_written_only_when_off") {
  const UserAction plain = UserAction::sex_together();
  REQUIRE(std::get<UserAction::SexTogether>(plain.value).protection);
  REQUIRE(sorted_dump(to_value(plain)) == sorted_dump(typed("sex_together")));
  const Json off = parse(R"({"type": "sex_together", "protection": false})");
  const auto a = from_value<UserAction>(off);
  REQUIRE(!std::get<UserAction::SexTogether>(a.value).protection);
  REQUIRE(sorted_dump(to_value(a)) == sorted_dump(off));
  // An explicit `true` is the plain action and is not written back.
  const Json on = parse(R"({"type": "sex_together", "protection": true})");
  REQUIRE(from_value<UserAction>(on) == plain);
  // Stored with `fkk` beside it, and read back as the action.
  const Value stored = stored_action(a, true);
  REQUIRE(stored.dump() ==
          Value::parse(R"({"type": "sex_together", "protection": false, "fkk": true})").dump());
  REQUIRE(from_value<UserAction>(stored) == a);
  // What the action is does not move.
  REQUIRE(together_kind(a) == std::optional{EventKind::HavingSexTogether});
  REQUIRE(together_group(a) == std::optional{ActionGroup::Sex});
  REQUIRE(refuses(a, {AffinityLine::Chemistry}));
  REQUIRE(together_text(a) == std::nullopt);
  const UserAction named = sex("姿势甲", std::nullopt, RemainClothing(), false, false);
  REQUIRE(refuses(named, {AffinityLine::Bond, AffinityLine::Chemistry}));
}

TEST_CASE("types::sex_together_is_the_passion_group") {
  const UserAction plain = UserAction::sex_together();
  REQUIRE(together_group(plain) == std::optional{ActionGroup::Sex});
  REQUIRE(together_kind(plain) == std::optional{EventKind::HavingSexTogether});
  REQUIRE(speaks_emotionally(plain));
  REQUIRE(refuses(plain, {AffinityLine::Chemistry}));
  REQUIRE(together_text(plain) == std::nullopt);
  const UserAction named = sex("姿势甲", std::nullopt, RemainClothing(), false, true);
  REQUIRE(refuses(named, {AffinityLine::Bond, AffinityLine::Chemistry}));
  REQUIRE(together_text(named) == Text{"姿势甲"});
}

TEST_CASE("types::three_nude_actions_name_their_events") {
  using enum EventKind;
  using Row = std::tuple<UserAction, std::string_view, EventKind>;
  const std::vector<Row> rows{
      {act<UserAction::YogaNakedTogether>(), "yoga_naked_together", NakedYogaTogether},
      {act<UserAction::HikeNakedTogether>(), "hike_naked_together", NakedHikingTogether},
      {
          act<UserAction::HotSpringNakedTogether>(),
          "hot_spring_naked_together",
          NakedHotSpringTogether,
      },
  };
  for (const auto& [a, wire, kind] : rows) {
    check_wire(a, wire);
    REQUIRE(together_kind(a) == std::optional{kind});
    REQUIRE(consumed(a) == std::nullopt);
    REQUIRE(status_ask(a) == std::nullopt);
    REQUIRE(together_text(a) == std::nullopt);
  }
}

TEST_CASE("types::nude_actions_place_the_kinds_a_chemistry_drop_ends") {
  const auto sorted = [](std::vector<EventKind> kinds) {
    std::ranges::sort(kinds, {}, [](EventKind k) { return as_str(k); });
    return kinds;
  };
  std::vector<EventKind> nude;
  for (const UserAction& a : all_actions()) {
    const auto placed = together_group(a);
    if (placed == ActionGroup::Nude || placed == ActionGroup::Sex) {
      if (const auto kind = together_kind(a)) {
        nude.push_back(*kind);
      }
    }
  }
  REQUIRE(sorted(nude) == sorted(std::vector<EventKind>(EventKind_ENDS_ON_CHEMISTRY_DROP.begin(),
                                                        EventKind_ENDS_ON_CHEMISTRY_DROP.end())));
}

TEST_CASE("types::every_together_action_has_its_group") {
  for (const UserAction& a : all_actions()) {
    std::optional<ActionGroup> want;
    if (contains(nude_actions(), a)) {
      want = ActionGroup::Nude;
    } else if (holds<UserAction::SexTogether>(a)) {
      want = ActionGroup::Sex;
    } else if (contains(thrill_actions(), a)) {
      want = ActionGroup::Thrill;
    } else if (together_kind(a)) {
      want = ActionGroup::General;
    }
    REQUIRE(together_group(a) == want);
  }
  for (const UserAction& a : std::vector<UserAction>{
           act<UserAction::FallAsleepTogether>(),
           act<UserAction::SwimTogether>(),
           act<UserAction::HotSpringTogether>(),
       }) {
    REQUIRE(together_group(a) == std::optional{ActionGroup::General});
  }
}

TEST_CASE("types::nude_actions_speak_emotionally") {
  for (const UserAction& a : all_actions()) {
    if (!together_kind(a)) {
      continue;
    }
    const auto placed = together_group(a);
    REQUIRE(speaks_emotionally(a) == (placed == ActionGroup::Nude || placed == ActionGroup::Sex));
  }
}

TEST_CASE("types::a_challenge_and_a_bet_are_social_actions") {
  for (const auto& [a, wire] : std::vector<std::pair<UserAction, std::string_view>>{
           {act<UserAction::Challenge>(), "challenge"},
           {act<UserAction::Bet>(), "bet"},
       }) {
    check_wire(a, wire);
    REQUIRE(together_kind(a) == std::nullopt);
    REQUIRE(refuses(a, {}));
    REQUIRE(!speaks_emotionally(a));
  }
}

TEST_CASE("types::mahjong_poker_and_a_cooking_challenge_are_social_actions") {
  for (const auto& [a, wire] : std::vector<std::pair<UserAction, std::string_view>>{
           {act<UserAction::PlayMahjong>(), "play_mahjong"},
           {act<UserAction::PlayPoker>(), "play_poker"},
           {act<UserAction::ChallengeCooking>(), "challenge_cooking"},
       }) {
    check_wire(a, wire);
    REQUIRE(together_kind(a) == std::nullopt);
    REQUIRE(group(a) == std::nullopt);
    REQUIRE(refuses(a, {}));
    REQUIRE(!speaks_emotionally(a));
    REQUIRE(!is_passion(a));
    REQUIRE(consumed(a) == std::nullopt);
    REQUIRE(status_ask(a) == std::nullopt);
    for (const bool compatible : {true, false}) {
      REQUIRE(fkk_undress(a, true, compatible) == std::nullopt);
    }
  }
}

TEST_CASE("types::the_four_together_actions_of_v2_11_3") {
  using enum AffinityLine;
  using Row =
      std::tuple<UserAction, std::string_view, EventKind, std::vector<AffinityLine>, UserAction>;
  const std::vector<Row> cases{
      {
          act<UserAction::FarmTogether>(),
          "farm_together",
          EventKind::FarmingTogether,
          {Bond},
          act<UserAction::CampTogether>(),
      },
      {
          act<UserAction::CatchFishTogether>(),
          "catch_fish_together",
          EventKind::CatchingFishTogether,
          {Bond},
          act<UserAction::HikeTogether>(),
      },
      {
          act<UserAction::CatchFishNakedTogether>(),
          "catch_fish_naked_together",
          EventKind::NakedCatchingFishTogether,
          {Bond, Chemistry},
          act<UserAction::HikeNakedTogether>(),
      },
      {
          act<UserAction::SeafoodTogether>(),
          "seafood_together",
          EventKind::EatingSeafoodTogether,
          {Chemistry},
          act<UserAction::BbqTogether>(),
      },
  };
  for (const auto& [a, wire, kind, lines, mirror] : cases) {
    check_wire(a, wire);
    REQUIRE(together_kind(a) == std::optional{kind});
    REQUIRE(refuses(a, lines));
    REQUIRE(refuses(a, refusal_lines(mirror)));
    REQUIRE(group(a) == group(mirror));
    REQUIRE(consumed(a) == consumed(mirror));
    REQUIRE(speaks_emotionally(a) == speaks_emotionally(mirror));
    for (const bool compatible : {true, false}) {
      REQUIRE(fkk_undress(a, true, compatible) == fkk_undress(mirror, true, compatible));
      REQUIRE(fkk_undress(a, false, compatible) == std::nullopt);
    }
    REQUIRE(together_text(a) == std::nullopt);
    REQUIRE(status_ask(a) == std::nullopt);
    REQUIRE(!is_passion(a));
  }
  // The naturism counterpart alone is answered in the `emotional` tone.
  REQUIRE(speaks_emotionally(act<UserAction::CatchFishNakedTogether>()));
  // `fkk` on catching fish reads as it does on a hike: half undressed for a compatible pair,
  // clothed otherwise; the naked one ignores it.
  REQUIRE(fkk_undress(act<UserAction::CatchFishTogether>(), true, true) ==
          std::optional{Undress::Half});
  REQUIRE(fkk_undress(act<UserAction::CatchFishTogether>(), true, false) == std::nullopt);
  REQUIRE(fkk_undress(act<UserAction::CatchFishNakedTogether>(), true, true) == std::nullopt);
  REQUIRE(fkk_undress(act<UserAction::FarmTogether>(), true, false) ==
          std::optional{Undress::Naked});
  // Seafood is one dish she takes; the other three hand her nothing.
  REQUIRE(consumed(act<UserAction::SeafoodTogether>()) == took(GivenItem::Cuisine, 1));
  for (const UserAction& a : std::vector<UserAction>{
           act<UserAction::FarmTogether>(),
           act<UserAction::CatchFishTogether>(),
           act<UserAction::CatchFishNakedTogether>(),
       }) {
    REQUIRE(consumed(a) == std::nullopt);
  }
}

TEST_CASE("types::a_refused_proposal_drops_no_line") {
  REQUIRE(refuses(act<UserAction::Propose>(), {}));
}

TEST_CASE("types::propose_is_a_plain_action") {
  const Json v = typed("propose");
  REQUIRE(sorted_dump(to_value(act<UserAction::Propose>())) == sorted_dump(v));
  REQUIRE(from_value<UserAction>(v) == act<UserAction::Propose>());
  REQUIRE(together_kind(act<UserAction::Propose>()) == std::nullopt);
}

TEST_CASE("types::break_up_is_a_plain_charged_action") {
  const Json v = typed("break_up");
  REQUIRE(sorted_dump(to_value(act<UserAction::BreakUp>())) == sorted_dump(v));
  REQUIRE(from_value<UserAction>(v) == act<UserAction::BreakUp>());
  REQUIRE(speaks_emotionally(act<UserAction::BreakUp>()));
  REQUIRE(refuses(act<UserAction::BreakUp>(), {}));
  REQUIRE(together_kind(act<UserAction::BreakUp>()) == std::nullopt);
  REQUIRE(consumed(act<UserAction::BreakUp>()) == std::nullopt);
}

TEST_CASE("types::propose_and_break_up_are_the_status_asks") {
  REQUIRE(status_ask(act<UserAction::Propose>()) == std::optional{StatusAsk::Propose});
  REQUIRE(status_ask(act<UserAction::BreakUp>()) == std::optional{StatusAsk::BreakUp});
  for (const UserAction& a : std::vector<UserAction>{
           act<UserAction::Kiss>(),
           UserAction::sex_together(),
           act<UserAction::FallAsleepTogether>(),
           act<UserAction::Challenge>(),
           act(UserAction::Custom{"x"}),
           date(DateDuration::Short, "海边", "看海"),
       }) {
    REQUIRE(status_ask(a) == std::nullopt);
  }
}

TEST_CASE("types::date_action_round_trips_and_drops_no_line") {
  const auto a = from_value<UserAction>(parse(R"({
    "type": "date", "duration": "mid", "place": "海边", "content": "看海"
  })"));
  REQUIRE(a == date(DateDuration::Mid, "海边", "看海"));
  REQUIRE(to_value(a).at("duration") == str("mid"));
  REQUIRE(refuses(a, {}));
  REQUIRE(!speaks_emotionally(a));
  REQUIRE(hours(DateDuration::Short) == 1);
  REQUIRE(hours(DateDuration::Mid) == 4);
  for (const DateDuration d : {DateDuration::Short, DateDuration::Mid}) {
    REQUIRE(DateDuration_parse(as_str(d)) == std::optional{d});
  }
  REQUIRE(DateDuration_parse("long") == std::nullopt);
}

TEST_CASE(
    "types::Event is default constructible, as get<Event>() needs, under clang and libstdc++") {
  static_assert(std::is_default_constructible_v<Event::UserMessage>);
  static_assert(std::is_default_constructible_v<Event>);
  REQUIRE(std::holds_alternative<Event::UserMessage>(Event{}.value));
}

TEST_CASE("types::event_user_message_defaults_prompt_traits_to_empty_vec") {
  const auto ev = from_value<Event>(parse(LEGACY_USER_MESSAGE));
  REQUIRE(user_message(ev).prompt_traits.empty());
}

TEST_CASE("types::event_user_message_defaults_audit_to_none") {
  const auto ev = from_value<Event>(parse(LEGACY_USER_MESSAGE));
  REQUIRE(user_message(ev).audit == std::nullopt);
}

TEST_CASE("types::event_user_message_defaults_tier_to_none") {
  const auto ev = from_value<Event>(parse(LEGACY_USER_MESSAGE));
  REQUIRE(user_message(ev).tier == std::nullopt);
}

TEST_CASE("types::user_message_defaults_scopes_when_absent") {
  const auto ev = from_value<Event>(parse(LEGACY_USER_MESSAGE));
  REQUIRE(user_message(ev).memory_scope == MemoryScope::NeutralAndRelationship);
  REQUIRE(user_message(ev).affinity_scope == AffinityScope::bond());
}

TEST_CASE("types::quote_defaults_to_none_and_event_omits_it") {
  // An event JSON without `quote` still parses, defaulting to None.
  const auto ev = from_value<Event>(parse(LEGACY_USER_MESSAGE));
  REQUIRE(user_message(ev).quote == std::nullopt);

  // A resolved quote round-trips through serde: the queue path serializes the whole event.
  const QuotedMessage q{
      .message_id = Uuid::nil(),
      .role = "assistant",
      .content = "那我们礼拜六去看展",
      .sent_at = Timestamp{},
      .trigger = std::nullopt,
  };
  const std::string s = to_value(q).dump();
  // `trigger: None` serializes without the key, so this also proves a pre-`trigger` payload (the
  // queue may hold old events) still parses.
  REQUIRE(s.find("trigger") == std::string::npos);
  REQUIRE(from_value<QuotedMessage>(parse(s)) == q);
}

TEST_CASE("types::user_action_line_maps_give_to_bond_and_the_rest_to_chemistry") {
  const UserAction medicine = give(GivenItem::Medicine, std::nullopt, 1);
  REQUIRE(refuses(medicine, {AffinityLine::Bond}));
  for (const UserAction& a : std::vector<UserAction>{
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
           act<UserAction::Strip>(),
           act<UserAction::ShowerTogether>(),
           act<UserAction::BathTogether>(),
           act<UserAction::SaunaTogether>(),
           act(UserAction::Custom{"x"}),
       }) {
    REQUIRE(refuses(a, {AffinityLine::Chemistry}));
  }
}

TEST_CASE("types::a_refused_gift_drops_bond_like_give") {
  REQUIRE(refuses(gift(ItemKind::Item, "摩托车"), {AffinityLine::Bond}));
}

TEST_CASE("types::a_refused_social_action_drops_no_line") {
  for (const UserAction& a : std::vector<UserAction>{
           act<UserAction::Bluff>(),
           act<UserAction::Threaten>(),
           act<UserAction::Trick>(),
       }) {
    REQUIRE(refuses(a, {}));
  }
}

TEST_CASE("types::a_refused_tip_drops_no_line") {
  REQUIRE(refuses(act(UserAction::Tip{20.0}), {}));
}

TEST_CASE("types::event_user_message_defaults_action_to_none") {
  const auto ev = from_value<Event>(parse(LEGACY_USER_MESSAGE));
  REQUIRE(user_message(ev).action == std::nullopt);
}

TEST_CASE("types::ask_massage_is_a_gesture") {
  const UserAction a = act<UserAction::AskMassage>();
  REQUIRE(together_kind(a) == std::nullopt);
  REQUIRE(refuses(a, {AffinityLine::Chemistry}));
  REQUIRE(!speaks_emotionally(a));
  REQUIRE(is_passion(a));
}

TEST_CASE("types::the_three_together_actions") {
  using enum EventKind;
  using Row = std::tuple<UserAction, std::string_view, EventKind, ActionGroup, bool>;
  const std::vector<Row> rows{
      {
          UserAction::dance_naked_together(),
          "dance_naked_together",
          NakedDancingTogether,
          ActionGroup::Nude,
          true,
      },
      {
          act<UserAction::MassageTogether>(),
          "massage_together",
          MassagingTogether,
          ActionGroup::General,
          false,
      },
      {
          act<UserAction::MassageNakedTogether>(),
          "massage_naked_together",
          NakedMassagingTogether,
          ActionGroup::Nude,
          true,
      },
  };
  for (const auto& [a, wire, kind, want_group, emotional] : rows) {
    check_wire(a, wire);
    REQUIRE(together_kind(a) == std::optional{kind});
    REQUIRE(together_group(a) == std::optional{want_group});
    REQUIRE(refuses(a, {AffinityLine::Chemistry}));
    REQUIRE(speaks_emotionally(a) == emotional);
    REQUIRE(!is_passion(a));
  }
  REQUIRE(clothed_counterpart(NakedDancingTogether) == std::optional{DancingTogether});
  REQUIRE(clothed_counterpart(NakedMassagingTogether) == std::optional{MassagingTogether});
}

TEST_CASE("types::a_style_changes_no_property_of_a_dance_action") {
  const std::array<UserAction, 3> plain{
      UserAction::ask_dancing(),
      UserAction::dance_together(),
      UserAction::dance_naked_together(),
  };
  for (const auto& with : {
           styled(DanceStyle::Pole, std::nullopt),
           styled(DanceStyle::Custom, "机械舞"),
       }) {
    for (std::size_t i = 0; i < plain.size(); ++i) {
      const UserAction& a = plain[i];
      const UserAction& b = with[i];
      REQUIRE(together_kind(a) == together_kind(b));
      REQUIRE(together_group(a) == together_group(b));
      REQUIRE(refuses(a, refusal_lines(b)));
      REQUIRE(speaks_emotionally(a) == speaks_emotionally(b));
      REQUIRE(is_passion(a) == is_passion(b));
      REQUIRE(consumed(a) == consumed(b));
    }
  }
}

TEST_CASE("types::the_dives_the_ski_and_the_surf_are_together_actions") {
  using enum EventKind;
  using Row = std::tuple<UserAction, std::string_view, EventKind, UserAction>;
  const std::vector<Row> rows{
      {
          act<UserAction::ScubaDiveTogether>(),
          "scuba_dive_together",
          ScubaDivingTogether,
          act<UserAction::SwimTogether>(),
      },
      {
          act<UserAction::SurfTogether>(),
          "surf_together",
          SurfingTogether,
          act<UserAction::SwimTogether>(),
      },
      {
          act<UserAction::WindsurfTogether>(),
          "windsurf_together",
          WindsurfingTogether,
          act<UserAction::SwimTogether>(),
      },
      {
          act<UserAction::SkiTogether>(),
          "ski_together",
          SkiingTogether,
          act<UserAction::HikeTogether>(),
      },
      {
          act<UserAction::FreeDiveTogether>(),
          "free_dive_together",
          FreeDivingTogether,
          act<UserAction::SkinnyDipTogether>(),
      },
      {
          act<UserAction::SurfNakedTogether>(),
          "surf_naked_together",
          NakedSurfingTogether,
          act<UserAction::SkinnyDipTogether>(),
      },
      {
          act<UserAction::SkiNakedTogether>(),
          "ski_naked_together",
          NakedSkiingTogether,
          act<UserAction::HikeNakedTogether>(),
      },
  };
  for (const auto& [a, wire, kind, model] : rows) {
    REQUIRE(sorted_dump(to_value(a)) == sorted_dump(typed(wire)));
    REQUIRE(together_kind(a) == std::optional{kind});
    const bool thrill = holds<UserAction::ScubaDiveTogether>(a) ||
                        holds<UserAction::SurfTogether>(a) ||
                        holds<UserAction::WindsurfTogether>(a) || holds<UserAction::SkiTogether>(a);
    if (thrill) {
      REQUIRE(together_group(a) == std::optional{ActionGroup::Thrill});
      REQUIRE(refuses(a, {AffinityLine::Bond}));
    } else {
      REQUIRE(together_group(a) == together_group(model));
      REQUIRE(refuses(a, refusal_lines(model)));
    }
    REQUIRE(speaks_emotionally(a) == speaks_emotionally(model));
    REQUIRE(is_passion(a) == is_passion(model));
    REQUIRE(consumed(a) == std::nullopt);
  }
}

TEST_CASE("types::ask_strip_shares_the_properties_of_strip") {
  const UserAction ask = act<UserAction::AskStrip>();
  const UserAction strip = act<UserAction::Strip>();
  REQUIRE(sorted_dump(to_value(ask)) == sorted_dump(typed("ask_strip")));
  REQUIRE(from_value<UserAction>(typed("ask_strip")) == ask);
  REQUIRE(together_kind(ask) == std::nullopt);
  REQUIRE(together_group(ask) == std::nullopt);
  REQUIRE(refuses(ask, refusal_lines(strip)));
  REQUIRE(speaks_emotionally(ask) == speaks_emotionally(strip));
  REQUIRE(speaks_emotionally(ask));
  REQUIRE(is_passion(ask) == is_passion(strip));
  REQUIRE(!is_passion(ask));
  REQUIRE(consumed(ask) == std::nullopt);
}

TEST_CASE("types::wear_styles_have_their_wire_names_words_and_groups") {
  using enum ActionGroup;
  using Zh = std::optional<std::string_view>;
  using Row = std::tuple<WearStyle, std::string_view, Zh, ActionGroup>;
  const auto table = std::to_array<Row>({
      {WearStyle::Home, "home", Zh{"家居服"}, General},
      {WearStyle::Casual, "casual", Zh{"休闲服"}, General},
      {WearStyle::Sportswear, "sportswear", Zh{"运动服"}, General},
      {WearStyle::WorkUniform, "work_uniform", Zh{"工作制服"}, General},
      {WearStyle::Underwear, "underwear", Zh{"内衣"}, Nude},
      {WearStyle::Lingerie, "lingerie", Zh{"性感内衣"}, Sex},
      {WearStyle::Swimsuit, "swimsuit", Zh{"泳衣"}, General},
      {WearStyle::Formal, "formal", Zh{"正装"}, General},
      {WearStyle::Gown, "gown", Zh{"礼服"}, General},
      {WearStyle::Military, "military", Zh{"军服"}, General},
      {WearStyle::Favorite, "favorite", Zh{"你最喜欢的那身衣服"}, General},
      {WearStyle::Folk, "folk", Zh{"民族服装"}, General},
      {WearStyle::Summer, "summer", Zh{"夏装（热裤、短裤这类）"}, General},
      {WearStyle::Winter, "winter", Zh{"冬装"}, General},
      {WearStyle::Maid, "maid", Zh{"女仆装"}, General},
      {WearStyle::Kimono, "kimono", Zh{"和服"}, General},
      {WearStyle::Qipao, "qipao", Zh{"旗袍"}, General},
      {WearStyle::Hawaiian, "hawaiian", Zh{"夏威夷衫"}, General},
      {WearStyle::Towel, "towel", Zh{"浴巾"}, Nude},
      {WearStyle::Bathrobe, "bathrobe", Zh{"浴袍"}, General},
      {WearStyle::Topless, "topless", Zh{"上空"}, Thrill},
      {WearStyle::Pajamas, "pajamas", Zh{"睡衣"}, General},
      {WearStyle::SexyPajamas, "sexy_pajamas", Zh{"性感睡衣"}, Sex},
      {WearStyle::Hanfu, "hanfu", Zh{"汉服"}, General},
      {WearStyle::CourtDress, "court_dress", Zh{"西式宫廷服"}, General},
      {WearStyle::Yuppie, "yuppie", Zh{"雅痞装"}, General},
      {WearStyle::Gentleman, "gentleman", Zh{"绅士服"}, General},
      {WearStyle::JkUniform, "jk_uniform", Zh{"日式校服（JK 制服）"}, General},
      {WearStyle::Jersey, "jersey", Zh{"球衣"}, General},
      {WearStyle::Yukata, "yukata", Zh{"日式浴衣"}, General},
      {WearStyle::Leaves, "leaves", Zh{"树叶做的衣服"}, Nude},
      {WearStyle::Leaf, "leaf", Zh{"几片树叶"}, Nude},
      {WearStyle::Ninja, "ninja", Zh{"忍者服"}, General},
      {WearStyle::Samurai, "samurai", Zh{"日本武士服"}, General},
      {WearStyle::Nurse, "nurse", Zh{"护士服"}, General},
      {WearStyle::Nun, "nun", Zh{"修女服"}, General},
      {WearStyle::Monk, "monk", Zh{"和尚服"}, General},
      {WearStyle::NakedApron, "naked_apron", Zh{"裸体围裙"}, Nude},
      {WearStyle::Custom, "custom", std::nullopt, General},
  });
  REQUIRE(WearStyle_ALL.size() == table.size());
  for (std::size_t i = 0; i < table.size(); ++i) {
    REQUIRE(WearStyle_ALL[i] == std::get<0>(table[i]));
  }
  for (const auto& [style, wire, words, style_group] : table) {
    REQUIRE(as_str(style) == wire);
    REQUIRE(WearStyle_parse(wire) == std::optional{style});
    REQUIRE(to_value(style) == str(wire));
    REQUIRE(zh(style) == words);
    REQUIRE(group(style) == style_group);
  }
  REQUIRE(WearStyle_parse("tango") == std::nullopt);
}

TEST_CASE("types::the_group_of_an_action_is_its_kinds_or_its_wear_styles") {
  for (const UserAction& a : all_actions()) {
    if (together_kind(a)) {
      REQUIRE(group(a) == together_group(a));
    }
  }
  REQUIRE(group(UserAction::ask_wear()) == std::optional{ActionGroup::General});
  for (const WearStyle s : WearStyle_ALL) {
    const UserAction a = wearing(s, std::nullopt);
    REQUIRE(group(a) == std::optional{group(s)});
    REQUIRE(together_group(a) == std::nullopt);
  }
  for (const UserAction& a : std::vector<UserAction>{
           act<UserAction::Kiss>(),
           act<UserAction::AskStrip>(),
           act<UserAction::Bet>(),
       }) {
    REQUIRE(group(a) == std::nullopt);
  }
}

TEST_CASE("types::ask_wear_accessory_round_trips_and_is_general") {
  using Row = std::tuple<Accessory, std::string_view, std::string_view, std::string_view,
                         std::string_view, std::string_view>;
  const auto words = std::to_array<Row>({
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
  REQUIRE(Accessory_ALL.size() == words.size());
  for (const auto& [item, wire, zh_of, worn_of, verb_of, refusal_of] : words) {
    REQUIRE(as_str(item) == wire);
    REQUIRE(Accessory_parse(wire) == std::optional{item});
    REQUIRE(std::tuple{zh(item), worn(item), verb(item), refusal(item)} ==
            std::tuple{zh_of, worn_of, verb_of, refusal_of});
    const UserAction a{UserAction::AskWearAccessory{item}};
    Json v = typed("ask_wear_accessory");
    v["accessory"] = std::string{wire};
    REQUIRE(sorted_dump(to_value(a)) == sorted_dump(v));
    REQUIRE(from_value<UserAction>(v) == a);
    REQUIRE(group(a) == std::optional{ActionGroup::General});
    REQUIRE(refuses(a, {AffinityLine::Chemistry}));
    REQUIRE(together_kind(a) == std::nullopt);
    REQUIRE(wear(a) == std::nullopt);
    REQUIRE(accessory(a) == std::optional{item});
    REQUIRE(fkk_undress(a, true, true) == std::nullopt);
    REQUIRE(!speaks_emotionally(a));
    REQUIRE(!is_passion(a));
  }
  REQUIRE(Accessory_parse("scarf") == std::nullopt);
  REQUIRE(accessory(UserAction::ask_wear()) == std::nullopt);
}

TEST_CASE("types::ask_wear_follows_its_group") {
  using enum AffinityLine;
  for (const WearStyle s : {WearStyle::Underwear, WearStyle::Towel, WearStyle::Lingerie}) {
    REQUIRE(speaks_emotionally(wearing(s, std::nullopt)));
  }
  for (const std::optional<WearStyle> style : {
           std::optional{WearStyle::Topless},
           std::optional{WearStyle::Maid},
           std::optional<WearStyle>{},
       }) {
    REQUIRE(!speaks_emotionally(wearing(style, std::nullopt)));
  }
  for (const WearStyle s : WearStyle_ALL) {
    if (s == WearStyle::Topless) {
      REQUIRE(refuses(wearing(s, std::nullopt), {Bond}));
    } else {
      REQUIRE(refuses(wearing(s, std::nullopt), {Chemistry}));
    }
  }
  REQUIRE(refuses(UserAction::ask_wear(), {Chemistry}));
  using Worn = std::pair<std::optional<WearStyle>, std::optional<std::string_view>>;
  const UserAction bare = UserAction::ask_wear();
  const UserAction custom = wearing(WearStyle::Custom, "x");
  const UserAction strip = act<UserAction::AskStrip>();
  REQUIRE(wear(bare) == std::optional{Worn{std::nullopt, std::nullopt}});
  REQUIRE(wear(custom) ==
          std::optional{Worn{WearStyle::Custom, std::optional<std::string_view>{"x"}}});
  REQUIRE(wear(strip) == std::nullopt);
  for (const WearStyle s : WearStyle_ALL) {
    const UserAction a = wearing(s, std::nullopt);
    REQUIRE(!is_passion(a));
    REQUIRE(together_kind(a) == std::nullopt);
    REQUIRE(consumed(a) == std::nullopt);
  }
}

TEST_CASE("types::wear returns a view into its argument, so a temporary is refused") {
  static_assert(kWearTakes<const UserAction&> && kWearTakes<UserAction&>);
  static_assert(!kWearTakes<UserAction> && !kWearTakes<const UserAction>);
  const UserAction custom = wearing(WearStyle::Custom, "kept");
  const auto worn = wear(custom);
  REQUIRE(worn == std::optional{std::pair{std::optional{WearStyle::Custom},
                                          std::optional<std::string_view>{"kept"}}});
}

TEST_CASE("types::wear_styles_kept_in_the_water") {
  using enum EventKind;
  const std::array wet5{
      SwimmingTogether,    ScubaDivingTogether, SurfingTogether,
      WindsurfingTogether, HotSpringTogether,   SaunaTogether,
  };
  const std::array kinds{
      SwimmingTogether,      ScubaDivingTogether,    SurfingTogether,
      WindsurfingTogether,   HotSpringTogether,      SaunaTogether,
      SkinnyDippingTogether, NakedHotSpringTogether, JoggingTogether,
  };
  for (const WearStyle s : WearStyle_ALL) {
    for (const EventKind k : kinds) {
      bool want = false;
      if (s == WearStyle::Swimsuit || s == WearStyle::Towel) {
        want = contains(wet5, k);
      } else if (s == WearStyle::Bathrobe || s == WearStyle::Yukata) {
        want = k == HotSpringTogether || k == SaunaTogether;
      }
      REQUIRE(kept_in(s, k) == want);
    }
  }
}

TEST_CASE("types::a_user_message_without_fkk_reads_false") {
  const auto ev = from_value<Event>(parse(LEGACY_USER_MESSAGE));
  REQUIRE(!user_message(ev).fkk);
}

TEST_CASE("types::fkk_undress_reads_the_kind_the_action_places") {
  REQUIRE(fkk_undress(act<UserAction::JogTogether>(), true, true) == std::optional{Undress::Half});
  REQUIRE(fkk_undress(act<UserAction::JogTogether>(), true, false) == std::nullopt);
  REQUIRE(fkk_undress(act<UserAction::WalkTogether>(), true, false) ==
          std::optional{Undress::Naked});
  REQUIRE(fkk_undress(act<UserAction::WalkTogether>(), false, true) == std::nullopt);
  REQUIRE(fkk_undress(act<UserAction::Kiss>(), true, true) == std::nullopt);
}

TEST_CASE("types::the_six_together_actions_of_this_batch") {
  using Row = std::tuple<UserAction, std::string_view, EventKind>;
  const std::vector<Row> rows{
      {act<UserAction::SparTogether>(), "spar_together", EventKind::SparringTogether},
      {act<UserAction::QuarrelTogether>(), "quarrel_together", EventKind::QuarrelingTogether},
      {act<UserAction::BuyCarTogether>(), "buy_car_together", EventKind::CarBuyingTogether},
      {act<UserAction::CampTogether>(), "camp_together", EventKind::CampingTogether},
      {act<UserAction::BbqTogether>(), "bbq_together", EventKind::BarbecuingTogether},
      {act<UserAction::HuntTogether>(), "hunt_together", EventKind::HuntingTogether},
  };
  for (const auto& [a, wire, kind] : rows) {
    check_wire(a, wire);
    REQUIRE(together_kind(a) == std::optional{kind});
    for (const bool compatible : {true, false}) {
      REQUIRE(fkk_undress(a, true, compatible) == std::optional{Undress::Naked});
    }
    REQUIRE(speaks_emotionally(a) == (a == act<UserAction::QuarrelTogether>()));
    REQUIRE(consumed(a) ==
            (a == act<UserAction::BbqTogether>() ? took(GivenItem::Cuisine, 1) : Consumed{}));
  }
  for (const UserAction& a : std::vector<UserAction>{
           act<UserAction::SparTogether>(),
           act<UserAction::HuntTogether>(),
           act<UserAction::CampTogether>(),
       }) {
    REQUIRE(refuses(a, {AffinityLine::Bond}));
  }
  for (const UserAction& a : std::vector<UserAction>{
           act<UserAction::BuyCarTogether>(),
           act<UserAction::BbqTogether>(),
       }) {
    REQUIRE(refuses(a, {AffinityLine::Chemistry}));
  }
  REQUIRE(refuses(act<UserAction::QuarrelTogether>(), {}));
}

TEST_CASE("types::leaf_ignores_fkk") {
  const UserAction leaf = wearing(WearStyle::Leaf, std::nullopt);
  REQUIRE(fkk_undress(leaf, true, true) == std::nullopt);
  REQUIRE(refuses(leaf, {AffinityLine::Chemistry}));
  REQUIRE(group(leaf) == std::optional{ActionGroup::Nude});
  REQUIRE(WearStyle_parse("leaf") == std::optional{WearStyle::Leaf});
}

TEST_CASE("types::fkk_on_ask_wear_is_half_undressed") {
  for (const WearStyle style : WearStyle_ALL) {
    const UserAction named = wearing(
        style, style == WearStyle::Custom ? std::optional<std::string>{"白衬衫"} : std::nullopt);
    const std::optional<Undress> want = (style != WearStyle::Topless && style != WearStyle::Leaf)
                                            ? std::optional{Undress::Half}
                                            : std::nullopt;
    REQUIRE(fkk_undress(named, true, true) == want);
    REQUIRE(fkk_undress(named, true, false) == std::nullopt);
    REQUIRE(fkk_undress(named, false, true) == std::nullopt);
  }
  REQUIRE(fkk_undress(wearing(std::nullopt, std::nullopt), true, true) ==
          std::optional{Undress::Half});
  REQUIRE(fkk_undress(wearing(std::nullopt, std::nullopt), true, false) == std::nullopt);
  REQUIRE(fkk_undress(act<UserAction::AskStrip>(), true, true) == std::nullopt);
}

TEST_CASE("types::the_seven_together_actions_of_v2_10_2_have_their_wire_names") {
  for (const auto& [action, wire] : std::vector<std::pair<UserAction, std::string_view>>{
           {act<UserAction::DiscoTogether>(), "disco_together"},
           {act<UserAction::RockClimbTogether>(), "rock_climb_together"},
           {act<UserAction::MushroomTogether>(), "mushroom_together"},
           {act<UserAction::SunbatheTogether>(), "sunbathe_together"},
           {act<UserAction::ViewHouseTogether>(), "view_house_together"},
           {act<UserAction::HotpotTogether>(), "hotpot_together"},
           {act<UserAction::HighSpeedRailTogether>(), "high_speed_rail_together"},
       }) {
    check_wire(action, wire);
  }
  for (const WearStyle style : {WearStyle::Swimsuit, WearStyle::Towel}) {
    REQUIRE(kept_in(style, EventKind::SunbathingTogether));
  }
  REQUIRE(!kept_in(WearStyle::Bathrobe, EventKind::SunbathingTogether));
}

TEST_CASE("types::the_five_together_actions_of_card_v1_6_have_their_wire_names") {
  using Row = std::tuple<UserAction, std::string_view, EventKind, GivenItem>;
  const std::vector<Row> rows{
      {act<UserAction::TreatMeal>(), "treat_meal", EventKind::EatingTogether, GivenItem::Cuisine},
      {
          act<UserAction::TreatMilkTea>(),
          "treat_milk_tea",
          EventKind::DrinkingMilkTeaTogether,
          GivenItem::MilkTea,
      },
      {
          act<UserAction::AskTreatMeal>(),
          "ask_treat_meal",
          EventKind::EatingTogether,
          GivenItem::Cuisine,
      },
      {
          act<UserAction::AskTreatMilkTea>(),
          "ask_treat_milk_tea",
          EventKind::DrinkingMilkTeaTogether,
          GivenItem::MilkTea,
      },
      {
          act<UserAction::CookTogether>(),
          "cook_together",
          EventKind::CookingTogether,
          GivenItem::Cuisine,
      },
  };
  for (const auto& [action, wire, kind, took_item] : rows) {
    check_wire(action, wire);
    REQUIRE(together_kind(action) == std::optional{kind});
    REQUIRE(consumed(action) == took(took_item, 1));
  }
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

TEST_CASE("types::Event writes every field and reads the serde shapes back") {
  const auto legacy = from_value<Event>(parse(LEGACY_USER_MESSAGE));
  const auto& message = user_message(legacy);
  REQUIRE(message.content == "hi");
  REQUIRE(message.message_id == uuid_of("00000000-0000-0000-0000-000000000001"));
  REQUIRE(message.prompt_traits.empty());
  REQUIRE(message.outfit == std::nullopt);
  REQUIRE(message.memory_scope == MemoryScope::NeutralAndRelationship);
  REQUIRE(message.affinity_scope == AffinityScope::bond());
  REQUIRE(
      to_value(legacy).dump() ==
      R"({"UserMessage":{"content":"hi","message_id":"00000000-0000-0000-0000-000000000001",)"
      R"("prompt_traits":[],"audit":null,"tier":null,"memory_scope":"neutral_and_relationship",)"
      R"("affinity_scope":{"warmth":true,"trust":false,"intrigue":false,"intimacy":true,)"
      R"("patience":false,"tension":true},"quote":null,"action":null,"outfit":null,)"
      R"("fkk":false}})");

  const Json full = parse(R"({"UserMessage": {
    "content": "你好",
    "message_id": "00000000-0000-0000-0000-0000000000AB",
    "prompt_traits": [{"tag": "nsfw_boost", "text": "be more daring"}, {"tag": "b", "text": ""}],
    "audit": {"user": "u_abc", "session_id": "conv_xyz", "metadata": {"plan": "pro", "a": 1}},
    "tier": "gold",
    "memory_scope": "relationship_only",
    "affinity_scope": {"warmth": false, "trust": true, "intrigue": true, "intimacy": false,
                       "patience": true, "tension": false},
    "quote": {"message_id": "00000000-0000-0000-0000-000000000000", "role": "assistant",
              "content": "那我们礼拜六去看展", "sent_at": "1970-01-01T00:00:00Z",
              "trigger": "周六有空吗"},
    "action": {"type": "dance_together", "style": "tango"},
    "outfit": "白衬衫",
    "fkk": true
  }})");
  const auto read = from_value<Event>(full);
  const auto& m = user_message(read);
  REQUIRE(m.prompt_traits.size() == 2);
  REQUIRE(m.audit.has_value());
  REQUIRE(m.tier == Text{"gold"});
  REQUIRE(m.memory_scope == MemoryScope::RelationshipOnly);
  REQUIRE(!m.affinity_scope.warmth);
  REQUIRE(m.affinity_scope.trust);
  REQUIRE(m.quote.has_value());
  REQUIRE(m.action ==
          std::optional{act(UserAction::DanceTogether{DanceStyle::Tango, std::nullopt})});
  REQUIRE(m.outfit == Text{"白衬衫"});
  REQUIRE(m.fkk);
  REQUIRE(sorted_dump(to_value(read)) == sorted_dump(parse(R"({"UserMessage": {
    "content": "你好",
    "message_id": "00000000-0000-0000-0000-0000000000ab",
    "prompt_traits": [{"tag": "nsfw_boost", "text": "be more daring"}, {"tag": "b", "text": ""}],
    "audit": {"user": "u_abc", "session_id": "conv_xyz", "metadata": {"plan": "pro", "a": 1}},
    "tier": "gold",
    "memory_scope": "relationship_only",
    "affinity_scope": {"warmth": false, "trust": true, "intrigue": true, "intimacy": false,
                       "patience": true, "tension": false},
    "quote": {"message_id": "00000000-0000-0000-0000-000000000000", "role": "assistant",
              "content": "那我们礼拜六去看展", "sent_at": "1970-01-01T00:00:00Z",
              "trigger": "周六有空吗"},
    "action": {"type": "dance_together", "style": "tango"},
    "outfit": "白衬衫",
    "fkk": true
  }})")));

  // Null is an absent optional field; the defaulted fields also read when they are missing.
  const auto nulls = from_value<Event>(parse(R"({"UserMessage": {
    "content": "hi", "message_id": "00000000-0000-0000-0000-000000000001",
    "audit": null, "tier": null, "quote": null, "action": null, "outfit": null,
    "unknown": {"deep": [1, 2]}
  }})"));
  REQUIRE(user_message(nulls).audit == std::nullopt);
  REQUIRE(user_message(nulls).quote == std::nullopt);
  REQUIRE(user_message(nulls).action == std::nullopt);
}

TEST_CASE("types::Event reads the unit variants") {
  const Event proactive{Event::ProactiveTrigger{}};
  const Event open{Event::AppOpen{}};
  REQUIRE(to_value(proactive) == str("ProactiveTrigger"));
  REQUIRE(to_value(open) == str("AppOpen"));
  REQUIRE(std::holds_alternative<Event::ProactiveTrigger>(
      from_value<Event>(str("ProactiveTrigger")).value));
  REQUIRE(std::holds_alternative<Event::AppOpen>(from_value<Event>(str("AppOpen")).value));
  // A unit variant also reads as a single-key object holding null.
  REQUIRE(std::holds_alternative<Event::AppOpen>(
      from_value<Event>(parse(R"({"AppOpen": null})")).value));
  REQUIRE(std::holds_alternative<Event::ProactiveTrigger>(
      from_value<Event>(parse(R"({"ProactiveTrigger": null})")).value));
}

TEST_CASE("types::Event rejects what serde rejects") {
  const std::string legacy_fields =
      R"("content": "hi", "message_id": "00000000-0000-0000-0000-000000000001")";
  const auto message = [&legacy_fields](const std::string& extra) {
    return R"({"UserMessage": {)" + legacy_fields + ", " + extra + "}}";
  };
  const std::vector<std::string> rejected{
      R"("UserMessage")",
      R"("Nope")",
      R"("")",
      R"({"Nope": null})",
      R"({})",
      R"({"AppOpen": null, "ProactiveTrigger": null})",
      R"({"AppOpen": {}})",
      R"({"AppOpen": 0})",
      R"({"AppOpen": false})",
      R"([])",
      "5",
      "null",
      "true",
      R"({"UserMessage": null})",
      R"({"UserMessage": []})",
      R"({"UserMessage": {}})",
      R"({"UserMessage": 5})",
      R"({"UserMessage": {"content": 1, "message_id": "00000000-0000-0000-0000-000000000001"}})",
      R"({"UserMessage": {"content": "hi", "message_id": "nope"}})",
      R"({"UserMessage": {"content": "hi", "message_id": 5}})",
      message(R"("prompt_traits": null)"),
      message(R"("prompt_traits": {})"),
      message(R"("prompt_traits": [{"tag": "a"}])"),
      message(R"("audit": 1)"),
      message(R"("audit": {"user": 1})"),
      message(R"("tier": 1)"),
      message(R"("memory_scope": null)"),
      message(R"("memory_scope": "bogus")"),
      message(R"("memory_scope": "None")"),
      message(R"("affinity_scope": null)"),
      message(R"("affinity_scope": {})"),
      message(R"("quote": {})"),
      message(R"("action": {"type": "bogus"})"),
      message(R"("action": "kiss")"),
      message(R"("outfit": 1)"),
      message(R"("fkk": null)"),
      message(R"("fkk": "true")"),
      message(R"("fkk": 1)"),
  };
  for (const std::string& text : rejected) {
    CAPTURE(text);
    REQUIRE_THROWS_AS(from_value<Event>(parse(text)), Json::exception);
  }
}

TEST_CASE("types::Event rejects a missing required field") {
  REQUIRE_THROWS_AS(
      from_value<Event>(
          parse(R"({"UserMessage": {"message_id": "00000000-0000-0000-0000-000000000001"}})")),
      Json::exception);
  REQUIRE_THROWS_AS(from_value<Event>(parse(R"({"UserMessage": {"content": "hi"}})")),
                    Json::exception);
}

TEST_CASE("types::ActionPlan holds what the PDE decides") {
  const ActionPlan plan{
      .action_type = ActionType::ReplyText,
      .reply_style = ReplyStyle::Warm,
      .affinity_deltas = AffinityDeltas(),
      .energy_cost = 0.5,
      .context_hints = {"a", "b"},
      .reply_mode = ReplyMode::Follow,
      .nudges = TurnNudges{.affirm = true},
      .clothing = "白衬衫",
      .image_caption = std::nullopt,
      .image_ref = ImageRef::Face,
      .aspect_ratio = std::nullopt,
      .action_response = ActionResponse::Accept,
      .refusal_free = false,
  };
  REQUIRE(plan.context_hints.size() == 2);
  REQUIRE(plan.nudges.affirm);
  REQUIRE(plan.image_ref == ImageRef::Face);
  REQUIRE(plan.action_response == std::optional{ActionResponse::Accept});
}

TEST_CASE("types::the seven together actions of v2.10.2 place their events") {
  using enum EventKind;
  using enum ActionGroup;
  using enum AffinityLine;
  using Row = std::tuple<UserAction, EventKind, ActionGroup, AffinityLine, Consumed>;
  const Consumed none;
  const Consumed cuisine = took(GivenItem::Cuisine, 1);
  const std::vector<Row> rows{
      {act<UserAction::DiscoTogether>(), DiscoTogether, Thrill, Bond, none},
      {act<UserAction::RockClimbTogether>(), RockClimbingTogether, Thrill, Bond, none},
      {act<UserAction::MushroomTogether>(), EatingMushroomsTogether, Thrill, Bond, none},
      {act<UserAction::SunbatheTogether>(), SunbathingTogether, General, Chemistry, none},
      {act<UserAction::ViewHouseTogether>(), HouseViewingTogether, General, Chemistry, none},
      {act<UserAction::HotpotTogether>(), EatingHotpotTogether, General, Chemistry, cuisine},
      {act<UserAction::HighSpeedRailTogether>(), OnHighSpeedRailTogether, General, Chemistry, none},
  };
  for (const auto& [a, kind, group_of, line, eaten] : rows) {
    REQUIRE(together_kind(a) == std::optional{kind});
    REQUIRE(together_group(a) == std::optional{group_of});
    REQUIRE(group(a) == std::optional{group_of});
    REQUIRE(refuses(a, {line}));
    REQUIRE(consumed(a) == eaten);
    REQUIRE(fkk_undress(a, true, true) == std::optional{Undress::Naked});
    REQUIRE(!speaks_emotionally(a));
  }
}

TEST_CASE("types::stored_fkk reads only a boolean true under the key") {
  const auto set = std::to_array<std::string_view>({
      R"({"fkk": true})",
      R"({"type": "kiss", "fkk": true, "response": "accept"})",
  });
  for (const std::string_view text : set) {
    REQUIRE(stored_fkk(Value::parse(text)));
  }
  const auto unset = std::to_array<std::string_view>({
      R"({"fkk": false})",
      R"({"fkk": 1})",
      R"({"fkk": "true"})",
      R"({"fkk": null})",
      R"({})",
      R"([])",
      "null",
      "true",
      R"({"FKK": true})",
  });
  for (const std::string_view text : unset) {
    REQUIRE(!stored_fkk(Value::parse(text)));
  }
}

TEST_CASE("types::PromptTrait, LlmAudit and QuotedMessage read serde's positional array") {
  // The elements fill the fields in declaration order.
  REQUIRE(round_trip<PromptTrait>(R"(["t","x"])") == R"({"tag":"t","text":"x"})");
  // A tail of `default` fields may be left out; a required field may not.
  REQUIRE(round_trip<LlmAudit>("[]") == "{}");
  REQUIRE(round_trip<LlmAudit>(R"(["u"])") == R"({"user":"u"})");
  REQUIRE(round_trip<LlmAudit>(R"(["u",null,{"b":1,"a":[1]}])") ==
          R"({"user":"u","metadata":{"a":[1],"b":1}})");
  const std::string quoted = R"("6f9619ff-8b86-d011-b42d-00c04fc964ff","user","hi",)"
                             R"("2026-12-13T08:00:00Z")";
  REQUIRE(round_trip<QuotedMessage>("[" + quoted + R"(,"t"])") ==
          R"({"message_id":"6f9619ff-8b86-d011-b42d-00c04fc964ff","role":"user","content":"hi",)"
          R"("sent_at":"2026-12-13T08:00:00Z","trigger":"t"})");
  REQUIRE(round_trip<QuotedMessage>("[" + quoted + "]") ==
          R"({"message_id":"6f9619ff-8b86-d011-b42d-00c04fc964ff","role":"user","content":"hi",)"
          R"("sent_at":"2026-12-13T08:00:00Z"})");
  const auto too_short = std::to_array<std::string_view>({
      R"(["t"])",
      "[]",
  });
  for (const std::string_view text : too_short) {
    REQUIRE_THROWS_AS(from_value<PromptTrait>(parse(text)), Json::exception);
  }
  REQUIRE_THROWS_AS(
      from_value<QuotedMessage>(parse(R"(["6f9619ff-8b86-d011-b42d-00c04fc964ff","user","hi"])")),
      Json::exception);
  // A long array, a wrong element, and an array in place of an element are rejected.
  const auto rejected = std::to_array<std::string_view>({
      R"(["t","x","y"])",
      R"(["t",1])",
      R"([["t","x"]])",
  });
  for (const std::string_view text : rejected) {
    REQUIRE_THROWS_AS(from_value<PromptTrait>(parse(text)), Json::exception);
  }
  const auto bad_audit = std::to_array<std::string_view>({
      R"([null,null,null,null])",
      R"([null,null,[]])",
      "[1]",
  });
  for (const std::string_view text : bad_audit) {
    REQUIRE_THROWS_AS(from_value<LlmAudit>(parse(text)), Json::exception);
  }
  REQUIRE_THROWS_AS(from_value<QuotedMessage>(parse("[" + quoted + R"(,"t","x"])")),
                    Json::exception);
}

TEST_CASE("types::UserAction reads serde's positional array, the tag first") {
  const auto accepted = std::to_array<std::pair<std::string_view, std::string_view>>({
      {R"(["kiss"])", R"({"type":"kiss"})"},
      {R"(["give","food","茶",3])", R"({"type":"give","item":"food","name":"茶","quantity":3})"},
      {R"(["give","food",null,1])", R"({"type":"give","item":"food","quantity":1})"},
      // A struct variant with only `default` fields may stop at any element.
      {R"(["ask_dancing"])", R"({"type":"ask_dancing"})"},
      {R"(["ask_dancing","tango"])", R"({"type":"ask_dancing","style":"tango"})"},
      {R"(["ask_dancing","tango","n"])", R"({"type":"ask_dancing","style":"tango","name":"n"})"},
      // The alias names the tag.
      {R"(["ask_for_dance","tango"])", R"({"type":"dance_together","style":"tango"})"},
      {R"(["sex_together"])", R"({"type":"sex_together"})"},
      {
          R"(["sex_together","pose","persona",{"active":"full_naked"},true,false])",
          R"({"type":"sex_together","name":"pose","active":"persona",)"
          R"("remain_clothing":{"active":"full_naked"},"ignore_orientation":true,)"
          R"("protection":false})",
      },
      {R"(["sex_together",null,null,true])", R"({"type":"sex_together","remain_clothing":true})"},
      {R"(["sex_together",null,null,{}])", R"({"type":"sex_together","remain_clothing":{}})"},
      {R"(["tip",5])", R"({"type":"tip","amount_usd":5.0})"},
      {R"(["gift","item","x"])", R"({"type":"gift","kind":"item","name":"x"})"},
      {
          R"(["date","short","p","c"])",
          R"({"type":"date","duration":"short","place":"p","content":"c"})",
      },
  });
  for (const auto& [text, expected] : accepted) {
    REQUIRE(round_trip<UserAction>(text) == expected);
  }
  const auto rejected = std::to_array<std::string_view>({
      "[]",
      // The tag is a variant name: not an index, not another array or object, not cased otherwise.
      R"([0,"food",null,1])",
      R"(["no_such_variant"])",
      R"([["kiss"]])",
      R"([{"type":"kiss"}])",
      R"(["Kiss"])",
      // A unit variant takes no elements after the tag.
      R"(["kiss",null])",
      R"(["kiss",1])",
      // A required field cannot be short, and nothing follows the last field.
      R"(["give","food",null])",
      R"(["give","food"])",
      R"(["give"])",
      R"(["give","food",null,1,null])",
      R"(["ask_dancing","tango","n",null])",
      R"(["tip"])",
      // `remain_clothing` is an untagged enum: its struct variant has no sequence form.
      R"(["sex_together",null,null,[]])",
  });
  for (const std::string_view text : rejected) {
    REQUIRE_THROWS_AS(from_value<UserAction>(parse(text)), Json::exception);
  }
}

TEST_CASE("types::Event reads a struct variant's positional array, not itself") {
  REQUIRE(
      round_trip<Event>(R"({"UserMessage":["hi","6f9619ff-8b86-d011-b42d-00c04fc964ff"]})") ==
      R"({"UserMessage":{"content":"hi","message_id":"6f9619ff-8b86-d011-b42d-00c04fc964ff",)"
      R"("prompt_traits":[],"audit":null,"tier":null,"memory_scope":"neutral_and_relationship",)"
      R"("affinity_scope":{"warmth":true,"trust":false,"intrigue":false,"intimacy":true,)"
      R"("patience":false,"tension":true},"quote":null,"action":null,"outfit":null,)"
      R"("fkk":false}})");
  // Every element, the nested structs and the action as arrays too.
  REQUIRE(round_trip<Event>(
              R"({"UserMessage":["hi","6f9619ff-8b86-d011-b42d-00c04fc964ff",[["a","b"]],)"
              R"(["u","s",{"k":1}],"gold","full",[true,true,true,true,true,true],)"
              R"(["6f9619ff-8b86-d011-b42d-00c04fc964ff","user","hi","2026-12-13T08:00:00Z"],)"
              R"(["give","food",null,2],"o",true]})") ==
          R"({"UserMessage":{"content":"hi","message_id":"6f9619ff-8b86-d011-b42d-00c04fc964ff",)"
          R"("prompt_traits":[{"tag":"a","text":"b"}],)"
          R"("audit":{"user":"u","session_id":"s","metadata":{"k":1}},"tier":"gold",)"
          R"("memory_scope":"full","affinity_scope":{"warmth":true,"trust":true,"intrigue":true,)"
          R"("intimacy":true,"patience":true,"tension":true},)"
          R"("quote":{"message_id":"6f9619ff-8b86-d011-b42d-00c04fc964ff","role":"user",)"
          R"("content":"hi","sent_at":"2026-12-13T08:00:00Z"},)"
          R"("action":{"type":"give","item":"food","quantity":2},"outfit":"o","fkk":true}})");
  const auto rejected = std::to_array<std::string_view>({
      // A required element is missing.
      R"({"UserMessage":["hi"]})",
      // A nested array that is one short, and one that is one long.
      R"({"UserMessage":["hi","6f9619ff-8b86-d011-b42d-00c04fc964ff",[],null,null,"none",)"
      R"([true,true,true,true,true],null,null,null,false]})",
      R"({"UserMessage":["hi","6f9619ff-8b86-d011-b42d-00c04fc964ff",[],null,null,"none",)"
      R"([true,true,true,true,true,true],null,null,null,false,null]})",
      // The enum itself, and a unit variant, have no sequence form.
      R"(["ProactiveTrigger"])",
      R"({"AppOpen":[]})",
  });
  for (const std::string_view text : rejected) {
    REQUIRE_THROWS_AS(from_value<Event>(parse(text)), Json::exception);
  }
  REQUIRE(round_trip<Event>(R"({"AppOpen":null})") == R"("AppOpen")");
}

TEST_CASE("types::SideClothing and RemainClothing have no sequence form") {
  const auto side = std::to_array<std::string_view>({
      R"(["full_naked"])",
      R"({"custom":["x"]})",
  });
  for (const std::string_view text : side) {
    REQUIRE_THROWS_AS(from_value<SideClothing>(parse(text)), Json::exception);
  }
  // The untagged `Sides` variant has no `visit_seq`, so even an empty array reads as none of them.
  const auto remain = std::to_array<std::string_view>({
      "[]",
      R"(["full_naked"])",
      "[null,null]",
      R"({"active":["full_naked"]})",
  });
  for (const std::string_view text : remain) {
    REQUIRE_THROWS_AS(from_value<RemainClothing>(parse(text)), Json::exception);
  }
}

TEST_CASE("types::UserAction reads a unit variant in a field as buffered content does") {
  // serde buffers the fields of an internally tagged enum, and the buffer reads a unit as `null`
  // or as an empty map: `{"food": {}}` is `"food"`, in an object and in an array.
  const auto accepted = std::to_array<std::pair<std::string_view, std::string_view>>({
      {
          R"({"type":"give","item":{"food":{}},"quantity":1})",
          R"({"type":"give","item":"food","quantity":1})",
      },
      {R"(["give",{"food":{}},null,1])", R"({"type":"give","item":"food","quantity":1})"},
      {R"(["give",{"food":null},null,1])", R"({"type":"give","item":"food","quantity":1})"},
      {
          R"({"type":"ask_dancing","style":{"tango":{}},"name":"n"})",
          R"({"type":"ask_dancing","style":"tango","name":"n"})",
      },
      {R"(["ask_dancing",{"tango":{}}])", R"({"type":"ask_dancing","style":"tango"})"},
      {
          R"({"type":"dance_together","style":{"tango":{}}})",
          R"({"type":"dance_together","style":"tango"})",
      },
      {
          R"(["dance_naked_together",{"tango":{}},"n"])",
          R"({"type":"dance_naked_together","style":"tango","name":"n"})",
      },
      {R"(["ask_wear",{"topless":{}},"n"])", R"({"type":"ask_wear","style":"topless","name":"n"})"},
      {
          R"({"type":"ask_wear_accessory","accessory":{"hat":{}}})",
          R"({"type":"ask_wear_accessory","accessory":"hat"})",
      },
      {
          R"(["sex_together","pose",{"persona":{}}])",
          R"({"type":"sex_together","name":"pose","active":"persona"})",
      },
      {
          R"({"type":"gift","kind":{"item":{}},"name":"x"})",
          R"({"type":"gift","kind":"item","name":"x"})",
      },
      {
          R"(["date",{"mid":{}},"p","c"])",
          R"({"type":"date","duration":"mid","place":"p","content":"c"})",
      },
  });
  for (const auto& [text, expected] : accepted) {
    REQUIRE(round_trip<UserAction>(text) == expected);
  }
  // The empty map is the whole allowance: a payload with anything in it, a second variant, an
  // unknown variant, a list, or no variant at all is still no unit variant.
  const auto rejected = std::to_array<std::string_view>({
      R"(["give",{"food":{"a":1}},null,1])",
      R"(["give",{"food":{"x":{}}},null,1])",
      R"(["give",{"food":[]},null,1])",
      R"(["give",{"food":{},"w":{}},null,1])",
      R"(["give",{"nope":{}},null,1])",
      R"(["give",{"":{}},null,1])",
      R"(["give",{},null,1])",
      R"(["give",[{"food":{}}],null,1])",
      R"({"type":"give","item":{"food":{"a":1}},"quantity":1})",
  });
  for (const std::string_view text : rejected) {
    REQUIRE_THROWS_AS(from_value<UserAction>(parse(text)), Json::exception);
  }
  // `stored_action` reads its action the same way.
  REQUIRE(
      stored_action(from_value<UserAction>(parse(R"(["give",{"food":{}},null,1])")), true).dump() ==
      R"({"fkk":true,"item":"food","quantity":1,"type":"give"})");
}

TEST_CASE("types::a unit variant outside a UserAction field is read from null alone") {
  // The same `{"v": {}}` is no unit variant to a bare enum, to the enums inside an untagged
  // `RemainClothing` and a `SideClothing`, or to an `Event` field that is not its action.
  REQUIRE_THROWS_AS(from_value<GivenItem>(parse(R"({"food":{}})")), Json::exception);
  REQUIRE_THROWS_AS(from_value<DanceStyle>(parse(R"({"tango":{}})")), Json::exception);
  REQUIRE_THROWS_AS(from_value<ItemKind>(parse(R"({"item":{}})")), Json::exception);
  REQUIRE_THROWS_AS(from_value<Party>(parse(R"({"user":{}})")), Json::exception);
  REQUIRE_THROWS_AS(from_value<DateDuration>(parse(R"({"short":{}})")), Json::exception);
  REQUIRE(from_value<GivenItem>(parse(R"({"food":null})")) == GivenItem::Food);
  REQUIRE_THROWS_AS(from_value<SideClothing>(parse(R"({"full_naked":{}})")), Json::exception);
  REQUIRE_THROWS_AS(from_value<SideClothing>(parse(R"({"custom":{}})")), Json::exception);
  REQUIRE_THROWS_AS(from_value<RemainClothing>(parse(R"({"active":{"full_naked":{}}})")),
                    Json::exception);
  const auto remain = std::to_array<std::string_view>({
      R"(["sex_together",null,null,{"active":{"full_naked":{}}}])",
      R"({"type":"sex_together","remain_clothing":{"passive":{"half_naked":{}}}})",
      R"({"type":"sex_together","active":{"persona":{}},"remain_clothing":{"active":{"full_naked":{}}}})",
  });
  for (const std::string_view text : remain) {
    REQUIRE_THROWS_AS(from_value<UserAction>(parse(text)), Json::exception);
  }
  const auto events = std::to_array<std::string_view>({
      R"({"UserMessage":{"content":"hi","message_id":"6f9619ff-8b86-d011-b42d-00c04fc964ff","memory_scope":{"full":{}}}})",
      R"({"UserMessage":["hi","6f9619ff-8b86-d011-b42d-00c04fc964ff",[],null,null,{"full":{}}]})",
      R"({"UserMessage":{"content":"hi","message_id":"6f9619ff-8b86-d011-b42d-00c04fc964ff","action":{"type":"sex_together","remain_clothing":{"active":{"full_naked":{}}}}}})",
  });
  for (const std::string_view text : events) {
    REQUIRE_THROWS_AS(from_value<Event>(parse(text)), Json::exception);
  }
  // An `Event`'s action is a `UserAction`, and reads as one, in an object and in an array.
  const std::string_view written =
      R"({"UserMessage":{"content":"hi","message_id":"6f9619ff-8b86-d011-b42d-00c04fc964ff",)"
      R"("prompt_traits":[],"audit":null,"tier":null,"memory_scope":"neutral_and_relationship",)"
      R"("affinity_scope":{"warmth":true,"trust":false,"intrigue":false,"intimacy":true,)"
      R"("patience":false,"tension":true},"quote":null,)"
      R"("action":{"type":"give","item":"food","quantity":1},"outfit":null,"fkk":false}})";
  REQUIRE(
      round_trip<Event>(
          R"({"UserMessage":{"content":"hi","message_id":"6f9619ff-8b86-d011-b42d-00c04fc964ff",)"
          R"("action":{"type":"give","item":{"food":{}},"quantity":1}}})") == written);
  REQUIRE(
      round_trip<Event>(
          R"({"UserMessage":{"content":"hi","message_id":"6f9619ff-8b86-d011-b42d-00c04fc964ff",)"
          R"("action":["give",{"food":{}},null,1]}})") == written);
}
