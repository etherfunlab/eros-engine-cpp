// SPDX-License-Identifier: MIT
#include "eros/core/types.hpp"

#include "eros/core/events.hpp"
#include "eros/core/json_read.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace eros::core {

namespace {

using detail::bad_type;
using detail::bad_value;
using detail::Fields;
using detail::find_field;
using detail::put_optional;
using detail::read_struct;
using detail::read_value;
using detail::Reading;
using detail::string_value;

template <class... Ts> struct overloaded : Ts... {
  using Ts::operator()...;
};

[[noreturn]] void bad_enumerator() { throw std::logic_error("enumerator out of range"); }

std::optional<std::string_view> as_deref(const std::optional<std::string>& value) {
  if (value) {
    return std::string_view{*value};
  }
  return std::nullopt;
}

template <class... Ts, class V> bool holds_any(const V& value) {
  return (std::holds_alternative<Ts>(value) || ...);
}

// ---- Wire strings of the fieldless enums ----

constexpr auto PARTY_WIRE = std::to_array<Wire<Party>>({
    {Party::User, "user"},
    {Party::Persona, "persona"},
});

constexpr auto DATE_DURATION_WIRE = std::to_array<Wire<DateDuration>>({
    {DateDuration::Short, "short"},
    {DateDuration::Mid, "mid"},
});

constexpr auto DANCE_STYLE_WIRE = std::to_array<Wire<DanceStyle>>({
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

constexpr auto WEAR_STYLE_WIRE = std::to_array<Wire<WearStyle>>({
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

constexpr auto ACCESSORY_WIRE = std::to_array<Wire<Accessory>>({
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

constexpr auto GIVEN_ITEM_WIRE = std::to_array<Wire<GivenItem>>({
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

constexpr auto ITEM_KIND_WIRE = std::to_array<Wire<ItemKind>>({
    {ItemKind::Item, "item"},
    {ItemKind::Clothing, "clothing"},
});

constexpr auto ACTION_RESPONSE_WIRE = std::to_array<Wire<ActionResponse>>({
    {ActionResponse::Accept, "accept"},
    {ActionResponse::Refuse, "refuse"},
});

constexpr auto IMAGE_REF_WIRE = std::to_array<Wire<ImageRef>>({
    {ImageRef::Face, "face"},
    {ImageRef::Previous, "previous"},
});

constexpr auto REPLY_STYLE_WIRE = std::to_array<Wire<ReplyStyle>>({
    {ReplyStyle::Warm, "Warm"},
    {ReplyStyle::Neutral, "Neutral"},
    {ReplyStyle::Cold, "Cold"},
    {ReplyStyle::Tsundere, "Tsundere"},
    {ReplyStyle::Excited, "Excited"},
});

constexpr auto REPLY_MODE_WIRE = std::to_array<Wire<ReplyMode>>({
    {ReplyMode::Listen, "listen"},
    {ReplyMode::Follow, "follow"},
    {ReplyMode::Ask, "ask"},
    {ReplyMode::Judge, "judge"},
});

// The together actions she may turn down only for not caring for the outdoors: a refusal drops
// bond.
const auto OUTDOOR_ACTIONS = std::to_array<UserAction>({
    UserAction{UserAction::JogTogether{}},
    UserAction{UserAction::HikeTogether{}},
    UserAction{UserAction::SkiTogether{}},
    UserAction{UserAction::FishTogether{}},
    UserAction{UserAction::CycleTogether{}},
    UserAction{UserAction::RideHorseTogether{}},
    UserAction{UserAction::CampTogether{}},
    UserAction{UserAction::FarmTogether{}},
    UserAction{UserAction::CatchFishTogether{}},
});

std::optional<RemainClothing::Sides> read_sides(const Json& j) {
  if (!j.is_object()) {
    return std::nullopt;
  }
  try {
    return read_struct(j, [](Fields& fields) {
      return RemainClothing::Sides{
          .active = fields.defaulted_option<SideClothing>("active"),
          .passive = fields.defaulted_option<SideClothing>("passive"),
      };
    });
  } catch (const Json::exception&) {
    return std::nullopt;
  }
}

// The variants' wire names, in the variants' order.
constexpr std::array<std::string_view, 97> USER_ACTION_WIRE{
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
};

using UserActionValue = decltype(UserAction::value);

static_assert(USER_ACTION_WIRE.size() == std::variant_size_v<UserActionValue>);

// What a variant adds to the object beside its `type`, in field order.

template <class T>
  requires std::is_empty_v<T>
void write_fields(Json& /*j*/, const T& /*variant*/) {}

// `ask_dancing`, `ask_wear`, `dance_together` and `dance_naked_together`: an optional style and
// an optional name.
template <class T>
  requires requires(const T& variant) {
    variant.style;
    variant.name;
  }
void write_fields(Json& j, const T& variant) {
  put_optional(j, "style", variant.style);
  put_optional(j, "name", variant.name);
}

void write_fields(Json& j, const UserAction::Give& variant) {
  j["item"] = variant.item;
  put_optional(j, "name", variant.name);
  j["quantity"] = variant.quantity;
}

void write_fields(Json& j, const UserAction::AskWearAccessory& variant) {
  j["accessory"] = variant.accessory;
}

void write_fields(Json& j, const UserAction::SexTogether& variant) {
  put_optional(j, "name", variant.name);
  put_optional(j, "active", variant.active);
  if (!is_default(variant.remain_clothing)) {
    j["remain_clothing"] = variant.remain_clothing;
  }
  if (variant.ignore_orientation) {
    j["ignore_orientation"] = true;
  }
  if (!variant.protection) {
    j["protection"] = false;
  }
}

void write_fields(Json& j, const UserAction::CustomTogether& variant) { j["text"] = variant.text; }

void write_fields(Json& j, const UserAction::Custom& variant) { j["text"] = variant.text; }

void write_fields(Json& j, const UserAction::Tip& variant) { j["amount_usd"] = variant.amount_usd; }

void write_fields(Json& j, const UserAction::Gift& variant) {
  j["kind"] = variant.kind;
  j["name"] = variant.name;
}

void write_fields(Json& j, const UserAction::Date& variant) {
  j["duration"] = variant.duration;
  j["place"] = variant.place;
  j["content"] = variant.content;
}

// The variant a `type` names, read from the fields that follow the tag.

template <class T>
  requires std::is_empty_v<T>
T read_fields(std::type_identity<T> /*variant*/, Fields& /*fields*/) {
  return T{};
}

template <class T>
  requires requires(const T& variant) {
    variant.style;
    variant.name;
  }
T read_fields(std::type_identity<T> /*variant*/, Fields& fields) {
  return T{
      .style = fields.defaulted_option<typename decltype(T::style)::value_type>("style"),
      .name = fields.defaulted_option<std::string>("name"),
  };
}

UserAction::Give read_fields(std::type_identity<UserAction::Give> /*variant*/, Fields& fields) {
  return UserAction::Give{
      .item = fields.required<GivenItem>("item"),
      .name = fields.defaulted_option<std::string>("name"),
      .quantity = fields.required<std::uint8_t>("quantity"),
  };
}

UserAction::AskWearAccessory
read_fields(std::type_identity<UserAction::AskWearAccessory> /*variant*/, Fields& fields) {
  return UserAction::AskWearAccessory{fields.required<Accessory>("accessory")};
}

UserAction::SexTogether read_fields(std::type_identity<UserAction::SexTogether> /*variant*/,
                                    Fields& fields) {
  return UserAction::SexTogether{
      .name = fields.defaulted_option<std::string>("name"),
      .active = fields.defaulted_option<Party>("active"),
      .remain_clothing = fields.defaulted<RemainClothing>("remain_clothing", RemainClothing{}),
      .ignore_orientation = fields.defaulted<bool>("ignore_orientation", false),
      .protection = fields.defaulted<bool>("protection", true),
  };
}

UserAction::CustomTogether read_fields(std::type_identity<UserAction::CustomTogether> /*variant*/,
                                       Fields& fields) {
  return UserAction::CustomTogether{fields.required<std::string>("text")};
}

UserAction::Custom read_fields(std::type_identity<UserAction::Custom> /*variant*/, Fields& fields) {
  return UserAction::Custom{fields.required<std::string>("text")};
}

UserAction::Tip read_fields(std::type_identity<UserAction::Tip> /*variant*/, Fields& fields) {
  return UserAction::Tip{fields.required<double>("amount_usd")};
}

UserAction::Gift read_fields(std::type_identity<UserAction::Gift> /*variant*/, Fields& fields) {
  return UserAction::Gift{
      .kind = fields.required<ItemKind>("kind"),
      .name = fields.required<std::string>("name"),
  };
}

UserAction::Date read_fields(std::type_identity<UserAction::Date> /*variant*/, Fields& fields) {
  return UserAction::Date{
      .duration = fields.required<DateDuration>("duration"),
      .place = fields.required<std::string>("place"),
      .content = fields.required<std::string>("content"),
  };
}

template <std::size_t I> UserAction read_action(Fields& fields) {
  using Variant = std::variant_alternative_t<I, UserActionValue>;
  return UserAction{read_fields(std::type_identity<Variant>{}, fields)};
}

template <std::size_t... I> constexpr auto action_readers(std::index_sequence<I...> /*indices*/) {
  return std::array<UserAction (*)(Fields&), sizeof...(I)>{&read_action<I>...};
}

constexpr auto USER_ACTION_READERS =
    action_readers(std::make_index_sequence<USER_ACTION_WIRE.size()>{});

} // namespace

// ---- PromptTrait, LlmAudit, QuotedMessage ----

void to_json(Json& j, const PromptTrait& value) {
  j = Json::object();
  j["tag"] = value.tag;
  j["text"] = value.text;
}

void from_json(const Json& j, PromptTrait& value) {
  value = read_struct(j, [](Fields& fields) {
    return PromptTrait{
        .tag = fields.required<std::string>("tag"),
        .text = fields.required<std::string>("text"),
    };
  });
}

namespace {

// `#[serde(default)] Option<Map<String, Value>>`: absent and null are none; any other type than an
// object fails.
std::optional<std::map<std::string, Value>> read_metadata(Fields& fields) {
  const Json* field = fields.next("metadata");
  if (field == nullptr || field->is_null()) {
    return std::nullopt;
  }
  if (!field->is_object()) {
    bad_type(*field, "object");
  }
  std::map<std::string, Value> metadata;
  for (const auto& [key, member] : field->items()) {
    metadata.emplace(key, member);
  }
  return metadata;
}

} // namespace

void to_json(Json& j, const LlmAudit& value) {
  j = Json::object();
  put_optional(j, "user", value.user);
  put_optional(j, "session_id", value.session_id);
  put_optional(j, "metadata", value.metadata);
}

void from_json(const Json& j, LlmAudit& value) {
  value = read_struct(j, [](Fields& fields) {
    return LlmAudit{
        .user = fields.defaulted_option<std::string>("user"),
        .session_id = fields.defaulted_option<std::string>("session_id"),
        .metadata = read_metadata(fields),
    };
  });
}

void to_json(Json& j, const QuotedMessage& value) {
  j = Json::object();
  j["message_id"] = value.message_id;
  j["role"] = value.role;
  j["content"] = value.content;
  j["sent_at"] = value.sent_at;
  put_optional(j, "trigger", value.trigger);
}

void from_json(const Json& j, QuotedMessage& value) {
  value = read_struct(j, [](Fields& fields) {
    return QuotedMessage{
        .message_id = fields.required<Uuid>("message_id"),
        .role = fields.required<std::string>("role"),
        .content = fields.required<std::string>("content"),
        .sent_at = fields.required<Timestamp>("sent_at"),
        .trigger = fields.defaulted_option<std::string>("trigger"),
    };
  });
}

// ---- Party, SideClothing, RemainClothing ----

void to_json(Json& j, Party value) { enum_to_json(j, value, PARTY_WIRE); }
void from_json(const Json& j, Party& value) { enum_from_json(j, value, PARTY_WIRE); }

void to_json(Json& j, const SideClothing& value) {
  std::visit(overloaded{
                 [&j](const SideClothing::FullNaked&) { j = "full_naked"; },
                 [&j](const SideClothing::HalfNaked&) { j = "half_naked"; },
                 [&j](const SideClothing::Custom& custom) {
                   j = Json::object();
                   j["custom"] = custom._0;
                 },
             },
             value.value);
}

void from_json(const Json& j, SideClothing& value) {
  if (j.is_string()) {
    const std::string& wire = string_value(j);
    if (wire == "full_naked") {
      value = SideClothing{SideClothing::FullNaked{}};
    } else if (wire == "half_naked") {
      value = SideClothing{SideClothing::HalfNaked{}};
    } else if (wire == "custom") {
      bad_value(j, "invalid type: unit variant, expected newtype variant");
    } else {
      bad_value(j, "unknown variant `" + wire + "`");
    }
    return;
  }
  if (!j.is_object()) {
    bad_type(j, "string or object");
  }
  if (j.size() != 1) {
    bad_value(j, "invalid value: map, expected map with a single key");
  }
  const std::string& wire = j.begin().key();
  const Json& content = j.begin().value();
  if (wire == "custom") {
    value = SideClothing{SideClothing::Custom{read_value<std::string>(content)}};
    return;
  }
  if (wire != "full_naked" && wire != "half_naked") {
    bad_value(j, "unknown variant `" + wire + "`");
  }
  // A unit variant carries a unit: JSON null.
  if (!content.is_null()) {
    bad_type(content, "null");
  }
  value = wire == "full_naked" ? SideClothing{SideClothing::FullNaked{}}
                               : SideClothing{SideClothing::HalfNaked{}};
}

bool is_default(const RemainClothing& self) {
  return self == RemainClothing{RemainClothing::Flag{false}};
}

void to_json(Json& j, const RemainClothing& value) {
  std::visit(overloaded{
                 [&j](const RemainClothing::Flag& flag) { j = flag._0; },
                 [&j](const RemainClothing::Sides& sides) {
                   j = Json::object();
                   put_optional(j, "active", sides.active);
                   put_optional(j, "passive", sides.passive);
                 },
             },
             value.value);
}

// Untagged: the variants are tried in order and the first that reads wins.
void from_json(const Json& j, RemainClothing& value) {
  if (j.is_boolean()) {
    value = RemainClothing{RemainClothing::Flag{j.get<bool>()}};
    return;
  }
  const auto sides = read_sides(j);
  if (!sides) {
    bad_value(j, "data did not match any variant of untagged enum RemainClothing");
  }
  value = RemainClothing{*sides};
}

// ---- DateDuration ----

void to_json(Json& j, DateDuration value) { enum_to_json(j, value, DATE_DURATION_WIRE); }
void from_json(const Json& j, DateDuration& value) { enum_from_json(j, value, DATE_DURATION_WIRE); }

std::int64_t hours(DateDuration self) {
  switch (self) {
  case DateDuration::Short:
    return 1;
  case DateDuration::Mid:
    return 4;
  }
  bad_enumerator();
}

std::string_view as_str(DateDuration self) {
  switch (self) {
  case DateDuration::Short:
    return "short";
  case DateDuration::Mid:
    return "mid";
  }
  bad_enumerator();
}

std::optional<DateDuration> DateDuration_parse(std::string_view s) {
  if (s == "short") {
    return DateDuration::Short;
  }
  if (s == "mid") {
    return DateDuration::Mid;
  }
  return std::nullopt;
}

// ---- DanceStyle ----

void to_json(Json& j, DanceStyle value) { enum_to_json(j, value, DANCE_STYLE_WIRE); }
void from_json(const Json& j, DanceStyle& value) { enum_from_json(j, value, DANCE_STYLE_WIRE); }

std::string_view as_str(DanceStyle self) {
  switch (self) {
  case DanceStyle::Ballroom:
    return "ballroom";
  case DanceStyle::Courtly:
    return "courtly";
  case DanceStyle::Sexy:
    return "sexy";
  case DanceStyle::Tiktok:
    return "tiktok";
  case DanceStyle::House:
    return "house";
  case DanceStyle::Hiphop:
    return "hiphop";
  case DanceStyle::Flamenco:
    return "flamenco";
  case DanceStyle::Oriental:
    return "oriental";
  case DanceStyle::Indian:
    return "indian";
  case DanceStyle::Arabic:
    return "arabic";
  case DanceStyle::Ballet:
    return "ballet";
  case DanceStyle::Jazz:
    return "jazz";
  case DanceStyle::Latin:
    return "latin";
  case DanceStyle::Tango:
    return "tango";
  case DanceStyle::Cossack:
    return "cossack";
  case DanceStyle::Austronesian:
    return "austronesian";
  case DanceStyle::Indigenous:
    return "indigenous";
  case DanceStyle::African:
    return "african";
  case DanceStyle::Kpop:
    return "kpop";
  case DanceStyle::Pole:
    return "pole";
  case DanceStyle::Folk:
    return "folk";
  case DanceStyle::Contemporary:
    return "contemporary";
  case DanceStyle::Geisha:
    return "geisha";
  case DanceStyle::Disco:
    return "disco";
  case DanceStyle::Street:
    return "street";
  case DanceStyle::Breaking:
    return "breaking";
  case DanceStyle::Popping:
    return "popping";
  case DanceStyle::Locking:
    return "locking";
  case DanceStyle::Waacking:
    return "waacking";
  case DanceStyle::Voguing:
    return "voguing";
  case DanceStyle::Krump:
    return "krump";
  case DanceStyle::Shuffle:
    return "shuffle";
  case DanceStyle::Hula:
    return "hula";
  case DanceStyle::Turkish:
    return "turkish";
  case DanceStyle::Taike:
    return "taike";
  case DanceStyle::Belly:
    return "belly";
  case DanceStyle::Custom:
    return "custom";
  }
  bad_enumerator();
}

std::optional<DanceStyle> DanceStyle_parse(std::string_view s) {
  for (const DanceStyle style : DanceStyle_ALL) {
    if (as_str(style) == s) {
      return style;
    }
  }
  return std::nullopt;
}

std::optional<std::string_view> zh(DanceStyle self) {
  switch (self) {
  case DanceStyle::Ballroom:
    return "交际舞";
  case DanceStyle::Courtly:
    return "宫廷舞";
  case DanceStyle::Sexy:
    return "性感的舞";
  case DanceStyle::Tiktok:
    return "TikTok 舞";
  case DanceStyle::House:
    return "House 舞";
  case DanceStyle::Hiphop:
    return "嘻哈舞";
  case DanceStyle::Flamenco:
    return "弗拉明戈";
  case DanceStyle::Oriental:
    return "东方古风舞";
  case DanceStyle::Indian:
    return "印度舞";
  case DanceStyle::Arabic:
    return "阿拉伯舞";
  case DanceStyle::Ballet:
    return "芭蕾";
  case DanceStyle::Jazz:
    return "爵士舞";
  case DanceStyle::Latin:
    return "拉丁舞";
  case DanceStyle::Tango:
    return "探戈";
  case DanceStyle::Cossack:
    return "哥萨克舞";
  case DanceStyle::Austronesian:
    return "南岛语族的传统舞";
  case DanceStyle::Indigenous:
    return "原住民的传统舞";
  case DanceStyle::African:
    return "非洲舞";
  case DanceStyle::Kpop:
    return "韩舞";
  case DanceStyle::Pole:
    return "钢管舞";
  case DanceStyle::Folk:
    return "民族舞";
  case DanceStyle::Contemporary:
    return "现代舞";
  case DanceStyle::Geisha:
    return "日本艺伎舞";
  case DanceStyle::Disco:
    return "迪斯科";
  case DanceStyle::Street:
    return "街舞";
  case DanceStyle::Breaking:
    return "霹雳舞";
  case DanceStyle::Popping:
    return "机械舞";
  case DanceStyle::Locking:
    return "锁舞";
  case DanceStyle::Waacking:
    return "甩手舞";
  case DanceStyle::Voguing:
    return "Voguing";
  case DanceStyle::Krump:
    return "狂派舞";
  case DanceStyle::Shuffle:
    return "曳步舞";
  case DanceStyle::Hula:
    return "夏威夷草裙舞";
  case DanceStyle::Turkish:
    return "土耳其舞";
  case DanceStyle::Taike:
    return "台客舞";
  case DanceStyle::Belly:
    return "埃及肚皮舞";
  case DanceStyle::Custom:
    return std::nullopt;
  }
  bad_enumerator();
}

std::string dance_words(DanceStyle style, std::optional<std::string_view> name) {
  const auto words = zh(style);
  if (words) {
    return std::string{*words};
  }
  if (name) {
    return "「" + std::string{*name} + "」";
  }
  return "舞";
}

// ---- WearStyle ----

void to_json(Json& j, WearStyle value) { enum_to_json(j, value, WEAR_STYLE_WIRE); }
void from_json(const Json& j, WearStyle& value) { enum_from_json(j, value, WEAR_STYLE_WIRE); }

std::string_view as_str(WearStyle self) {
  switch (self) {
  case WearStyle::Home:
    return "home";
  case WearStyle::Casual:
    return "casual";
  case WearStyle::Sportswear:
    return "sportswear";
  case WearStyle::WorkUniform:
    return "work_uniform";
  case WearStyle::Underwear:
    return "underwear";
  case WearStyle::Lingerie:
    return "lingerie";
  case WearStyle::Swimsuit:
    return "swimsuit";
  case WearStyle::Formal:
    return "formal";
  case WearStyle::Gown:
    return "gown";
  case WearStyle::Military:
    return "military";
  case WearStyle::Favorite:
    return "favorite";
  case WearStyle::Folk:
    return "folk";
  case WearStyle::Summer:
    return "summer";
  case WearStyle::Winter:
    return "winter";
  case WearStyle::Maid:
    return "maid";
  case WearStyle::Kimono:
    return "kimono";
  case WearStyle::Qipao:
    return "qipao";
  case WearStyle::Hawaiian:
    return "hawaiian";
  case WearStyle::Towel:
    return "towel";
  case WearStyle::Bathrobe:
    return "bathrobe";
  case WearStyle::Topless:
    return "topless";
  case WearStyle::Pajamas:
    return "pajamas";
  case WearStyle::SexyPajamas:
    return "sexy_pajamas";
  case WearStyle::Hanfu:
    return "hanfu";
  case WearStyle::CourtDress:
    return "court_dress";
  case WearStyle::Yuppie:
    return "yuppie";
  case WearStyle::Gentleman:
    return "gentleman";
  case WearStyle::JkUniform:
    return "jk_uniform";
  case WearStyle::Jersey:
    return "jersey";
  case WearStyle::Yukata:
    return "yukata";
  case WearStyle::Leaves:
    return "leaves";
  case WearStyle::Leaf:
    return "leaf";
  case WearStyle::Ninja:
    return "ninja";
  case WearStyle::Samurai:
    return "samurai";
  case WearStyle::Nurse:
    return "nurse";
  case WearStyle::Nun:
    return "nun";
  case WearStyle::Monk:
    return "monk";
  case WearStyle::NakedApron:
    return "naked_apron";
  case WearStyle::Custom:
    return "custom";
  }
  bad_enumerator();
}

std::optional<WearStyle> WearStyle_parse(std::string_view s) {
  for (const WearStyle style : WearStyle_ALL) {
    if (as_str(style) == s) {
      return style;
    }
  }
  return std::nullopt;
}

std::optional<std::string_view> zh(WearStyle self) {
  switch (self) {
  case WearStyle::Home:
    return "家居服";
  case WearStyle::Casual:
    return "休闲服";
  case WearStyle::Sportswear:
    return "运动服";
  case WearStyle::WorkUniform:
    return "工作制服";
  case WearStyle::Underwear:
    return "内衣";
  case WearStyle::Lingerie:
    return "性感内衣";
  case WearStyle::Swimsuit:
    return "泳衣";
  case WearStyle::Formal:
    return "正装";
  case WearStyle::Gown:
    return "礼服";
  case WearStyle::Military:
    return "军服";
  case WearStyle::Favorite:
    return "你最喜欢的那身衣服";
  case WearStyle::Folk:
    return "民族服装";
  case WearStyle::Summer:
    return "夏装（热裤、短裤这类）";
  case WearStyle::Winter:
    return "冬装";
  case WearStyle::Maid:
    return "女仆装";
  case WearStyle::Kimono:
    return "和服";
  case WearStyle::Qipao:
    return "旗袍";
  case WearStyle::Hawaiian:
    return "夏威夷衫";
  case WearStyle::Towel:
    return "浴巾";
  case WearStyle::Bathrobe:
    return "浴袍";
  case WearStyle::Topless:
    return "上空";
  case WearStyle::Pajamas:
    return "睡衣";
  case WearStyle::SexyPajamas:
    return "性感睡衣";
  case WearStyle::Hanfu:
    return "汉服";
  case WearStyle::CourtDress:
    return "西式宫廷服";
  case WearStyle::Yuppie:
    return "雅痞装";
  case WearStyle::Gentleman:
    return "绅士服";
  case WearStyle::JkUniform:
    return "日式校服（JK 制服）";
  case WearStyle::Jersey:
    return "球衣";
  case WearStyle::Yukata:
    return "日式浴衣";
  case WearStyle::Leaves:
    return "树叶做的衣服";
  case WearStyle::Leaf:
    return "几片树叶";
  case WearStyle::Ninja:
    return "忍者服";
  case WearStyle::Samurai:
    return "日本武士服";
  case WearStyle::Nurse:
    return "护士服";
  case WearStyle::Nun:
    return "修女服";
  case WearStyle::Monk:
    return "和尚服";
  case WearStyle::NakedApron:
    return "裸体围裙";
  case WearStyle::Custom:
    return std::nullopt;
  }
  bad_enumerator();
}

std::optional<std::string> wear_words(WearStyle style, std::optional<std::string_view> name) {
  const auto words = zh(style);
  if (words) {
    return std::string{*words};
  }
  if (name) {
    return "「" + std::string{*name} + "」";
  }
  return std::nullopt;
}

// ---- Accessory ----

void to_json(Json& j, Accessory value) { enum_to_json(j, value, ACCESSORY_WIRE); }
void from_json(const Json& j, Accessory& value) { enum_from_json(j, value, ACCESSORY_WIRE); }

std::string_view as_str(Accessory self) {
  switch (self) {
  case Accessory::Mask:
    return "mask";
  case Accessory::Necklace:
    return "necklace";
  case Accessory::Earrings:
    return "earrings";
  case Accessory::Lipstick:
    return "lipstick";
  case Accessory::Shoes:
    return "shoes";
  case Accessory::Socks:
    return "socks";
  case Accessory::Stockings:
    return "stockings";
  case Accessory::Hat:
    return "hat";
  case Accessory::TattooSticker:
    return "tattoo_sticker";
  }
  bad_enumerator();
}

std::optional<Accessory> Accessory_parse(std::string_view s) {
  for (const Accessory accessory : Accessory_ALL) {
    if (as_str(accessory) == s) {
      return accessory;
    }
  }
  return std::nullopt;
}

std::string_view zh(Accessory self) {
  switch (self) {
  case Accessory::Mask:
    return "口罩";
  case Accessory::Necklace:
    return "项链";
  case Accessory::Earrings:
    return "耳环";
  case Accessory::Lipstick:
    return "口红";
  case Accessory::Shoes:
    return "鞋子";
  case Accessory::Socks:
    return "袜子";
  case Accessory::Stockings:
    return "丝袜";
  case Accessory::Hat:
    return "帽子";
  case Accessory::TattooSticker:
    return "纹身贴纸";
  }
  bad_enumerator();
}

std::string_view worn(Accessory self) {
  switch (self) {
  case Accessory::Lipstick:
    return "涂着口红";
  case Accessory::Mask:
    return "戴着口罩";
  case Accessory::Necklace:
    return "戴着项链";
  case Accessory::Earrings:
    return "戴着耳环";
  case Accessory::Shoes:
    return "穿着鞋子";
  case Accessory::Socks:
    return "穿着袜子";
  case Accessory::Stockings:
    return "穿着丝袜";
  case Accessory::Hat:
    return "戴着帽子";
  case Accessory::TattooSticker:
    return "贴着纹身贴纸";
  }
  bad_enumerator();
}

std::string_view verb(Accessory self) {
  switch (self) {
  case Accessory::Lipstick:
    return "涂上";
  case Accessory::Shoes:
  case Accessory::Socks:
  case Accessory::Stockings:
    return "穿上";
  case Accessory::TattooSticker:
    return "贴上";
  case Accessory::Mask:
  case Accessory::Necklace:
  case Accessory::Earrings:
  case Accessory::Hat:
    return "戴上";
  }
  bad_enumerator();
}

std::string_view refusal(Accessory self) {
  switch (self) {
  case Accessory::Lipstick:
    return "不涂";
  case Accessory::Shoes:
  case Accessory::Socks:
  case Accessory::Stockings:
    return "不穿";
  case Accessory::TattooSticker:
    return "不贴";
  case Accessory::Mask:
  case Accessory::Necklace:
  case Accessory::Earrings:
  case Accessory::Hat:
    return "不戴";
  }
  bad_enumerator();
}

// ---- GivenItem, ItemKind ----

void to_json(Json& j, GivenItem value) { enum_to_json(j, value, GIVEN_ITEM_WIRE); }
void from_json(const Json& j, GivenItem& value) { enum_from_json(j, value, GIVEN_ITEM_WIRE); }

void to_json(Json& j, ItemKind value) { enum_to_json(j, value, ITEM_KIND_WIRE); }
void from_json(const Json& j, ItemKind& value) { enum_from_json(j, value, ITEM_KIND_WIRE); }

std::string_view as_str(ItemKind self) {
  switch (self) {
  case ItemKind::Item:
    return "item";
  case ItemKind::Clothing:
    return "clothing";
  }
  bad_enumerator();
}

std::optional<ItemKind> ItemKind_parse(std::string_view s) {
  if (s == "item") {
    return ItemKind::Item;
  }
  if (s == "clothing") {
    return ItemKind::Clothing;
  }
  return std::nullopt;
}

// ---- UserAction ----

UserAction UserAction::sex_together() {
  const SexTogether plain{
      .name = std::nullopt,
      .active = std::nullopt,
      .remain_clothing = RemainClothing{RemainClothing::Flag{false}},
      .ignore_orientation = false,
      .protection = true,
  };
  return UserAction{plain};
}

UserAction UserAction::ask_wear() {
  return UserAction{AskWear{.style = std::nullopt, .name = std::nullopt}};
}

UserAction UserAction::ask_dancing() {
  return UserAction{AskDancing{.style = std::nullopt, .name = std::nullopt}};
}

UserAction UserAction::dance_together() {
  return UserAction{DanceTogether{.style = std::nullopt, .name = std::nullopt}};
}

UserAction UserAction::dance_naked_together() {
  return UserAction{DanceNakedTogether{.style = std::nullopt, .name = std::nullopt}};
}

void to_json(Json& j, const UserAction& value) {
  j = Json::object();
  j["type"] = std::string{USER_ACTION_WIRE[value.value.index()]};
  std::visit([&j](const auto& variant) { write_fields(j, variant); }, value.value);
}

// Internally tagged: the tag is the `type` member of an object, or the first element of an array,
// and the variant's fields follow. serde buffers them, so they read as buffered content does.
void from_json(const Json& j, UserAction& value) {
  value = read_struct(
      j,
      [&j](Fields& fields) {
        const Json* tag = fields.next("type");
        if (tag == nullptr) {
          bad_value(j, "missing field `type`");
        }
        const std::string& type = string_value(*tag);
        // A stored `ask_for_dance`, removed as an action type, reads as `dance_together`.
        const std::string_view wire =
            type == "ask_for_dance" ? "dance_together" : std::string_view{type};
        const auto index = static_cast<std::size_t>(std::ranges::find(USER_ACTION_WIRE, wire) -
                                                    USER_ACTION_WIRE.begin());
        if (index == USER_ACTION_WIRE.size()) {
          bad_value(j, "unknown variant `" + type + "`");
        }
        return USER_ACTION_READERS[index](fields);
      },
      Reading::Buffered);
}

bool is_passion(const UserAction& self) {
  return holds_any<UserAction::FrenchKiss, UserAction::Tease, UserAction::Lick, UserAction::Touch,
                   UserAction::AskMassage>(self.value);
}

std::optional<std::string> together_text(const UserAction& self) {
  if (const auto* custom = std::get_if<UserAction::CustomTogether>(&self.value)) {
    return custom->text;
  }
  if (const auto* sex = std::get_if<UserAction::SexTogether>(&self.value)) {
    return sex->name;
  }
  if (holds_any<UserAction::DanceTogether, UserAction::DanceNakedTogether>(self.value)) {
    return dance_words(self);
  }
  return std::nullopt;
}

std::optional<std::string> dance_words(const UserAction& self) {
  const auto words = [](const auto& dance) -> std::optional<std::string> {
    if (!dance.style) {
      return std::nullopt;
    }
    return dance_words(*dance.style, as_deref(dance.name));
  };
  if (const auto* ask = std::get_if<UserAction::AskDancing>(&self.value)) {
    return words(*ask);
  }
  if (const auto* together = std::get_if<UserAction::DanceTogether>(&self.value)) {
    return words(*together);
  }
  if (const auto* naked = std::get_if<UserAction::DanceNakedTogether>(&self.value)) {
    return words(*naked);
  }
  return std::nullopt;
}

std::optional<std::pair<std::optional<WearStyle>, std::optional<std::string_view>>>
wear(const UserAction& self) {
  if (const auto* ask = std::get_if<UserAction::AskWear>(&self.value)) {
    return std::pair{ask->style, as_deref(ask->name)};
  }
  return std::nullopt;
}

std::optional<Accessory> accessory(const UserAction& self) {
  if (const auto* ask = std::get_if<UserAction::AskWearAccessory>(&self.value)) {
    return ask->accessory;
  }
  return std::nullopt;
}

std::optional<std::pair<GivenItem, std::uint8_t>> consumed(const UserAction& self) {
  if (const auto* give = std::get_if<UserAction::Give>(&self.value)) {
    return std::pair{give->item, give->quantity};
  }
  if (std::holds_alternative<UserAction::SmokeTogether>(self.value)) {
    return std::pair{GivenItem::Cigarette, std::uint8_t{1}};
  }
  if (std::holds_alternative<UserAction::SmokeWeedTogether>(self.value)) {
    return std::pair{GivenItem::Herb, std::uint8_t{1}};
  }
  if (std::holds_alternative<UserAction::DrinkTogether>(self.value)) {
    return std::pair{GivenItem::Alcohol, std::uint8_t{1}};
  }
  if (holds_any<UserAction::HotpotTogether, UserAction::TreatMeal, UserAction::AskTreatMeal,
                UserAction::CookTogether, UserAction::BbqTogether, UserAction::SeafoodTogether>(
          self.value)) {
    return std::pair{GivenItem::Cuisine, std::uint8_t{1}};
  }
  if (holds_any<UserAction::TreatMilkTea, UserAction::AskTreatMilkTea>(self.value)) {
    return std::pair{GivenItem::MilkTea, std::uint8_t{1}};
  }
  return std::nullopt;
}

Value stored_action(const UserAction& action, bool fkk) {
  Value stored = Json(action);
  if (fkk && stored.is_object()) {
    stored["fkk"] = true;
  }
  return stored;
}

bool stored_fkk(const Value& raw) {
  if (!raw.is_object()) {
    return false;
  }
  const Value* fkk = find_field(raw, "fkk");
  return fkk != nullptr && fkk->is_boolean() && fkk->get<bool>();
}

// ---- ActionResponse, ImageRef, ActionType, ReplyStyle, ReplyMode, TurnNudges ----

void to_json(Json& j, ActionResponse value) { enum_to_json(j, value, ACTION_RESPONSE_WIRE); }
void from_json(const Json& j, ActionResponse& value) {
  enum_from_json(j, value, ACTION_RESPONSE_WIRE);
}
ActionResponse read_action_response(json::JsonReader& reader) {
  return json::read_unit_enum(reader, ACTION_RESPONSE_WIRE);
}

std::string_view as_str(ActionResponse self) {
  switch (self) {
  case ActionResponse::Accept:
    return "accept";
  case ActionResponse::Refuse:
    return "refuse";
  }
  bad_enumerator();
}

void to_json(Json& j, ImageRef value) { enum_to_json(j, value, IMAGE_REF_WIRE); }
void from_json(const Json& j, ImageRef& value) { enum_from_json(j, value, IMAGE_REF_WIRE); }
ImageRef read_image_ref(json::JsonReader& reader) {
  return json::read_unit_enum(reader, IMAGE_REF_WIRE);
}

bool is_text_reply(ActionType self) {
  return self == ActionType::ReplyText || self == ActionType::ReplyImage ||
         self == ActionType::ReplyTextImage;
}

bool promises_image(ActionType self) {
  return self == ActionType::ReplyImage || self == ActionType::ReplyTextImage;
}

bool bears_text(ActionType self) {
  return self == ActionType::ReplyText || self == ActionType::ReplyTextImage;
}

void to_json(Json& j, ReplyStyle value) { enum_to_json(j, value, REPLY_STYLE_WIRE); }
void from_json(const Json& j, ReplyStyle& value) { enum_from_json(j, value, REPLY_STYLE_WIRE); }

void to_json(Json& j, ReplyMode value) { enum_to_json(j, value, REPLY_MODE_WIRE); }
void from_json(const Json& j, ReplyMode& value) { enum_from_json(j, value, REPLY_MODE_WIRE); }
ReplyMode read_reply_mode(json::JsonReader& reader) {
  return json::read_unit_enum(reader, REPLY_MODE_WIRE);
}

std::string_view as_str(ReplyMode self) {
  switch (self) {
  case ReplyMode::Listen:
    return "listen";
  case ReplyMode::Follow:
    return "follow";
  case ReplyMode::Ask:
    return "ask";
  case ReplyMode::Judge:
    return "judge";
  }
  bad_enumerator();
}

void to_json(Json& j, const TurnNudges& value) {
  j = Json::object();
  j["affirm"] = value.affirm;
  j["share_slice"] = value.share_slice;
  j["open_question"] = value.open_question;
}

// ---- The rest of `types`: what names another module ----

namespace {

// The event a together action places, by action type; nullopt for every other action.
template <class V> constexpr std::optional<EventKind> PLACES{};

template <>
constexpr std::optional<EventKind> PLACES<UserAction::ShowerTogether>{EventKind::ShoweringTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::BathTogether>{EventKind::BathingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::SaunaTogether>{EventKind::SaunaTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::HotSpringTogether>{
    EventKind::HotSpringTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::FightTogether>{EventKind::FightingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::ToiletTogether>{
    EventKind::UsingToiletTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::SmokeTogether>{EventKind::SmokingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::FallAsleepTogether>{
    EventKind::AsleepTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::SexTogether>{EventKind::HavingSexTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::WalkTogether>{EventKind::WalkingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::SmokeWeedTogether>{
    EventKind::SmokingWeedTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::JogTogether>{EventKind::JoggingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::YogaTogether>{EventKind::YogaTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::StargazeTogether>{
    EventKind::StargazingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::RideHorseTogether>{
    EventKind::HorseRidingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::StreakTogether>{EventKind::StreakingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::DrinkTogether>{EventKind::DrinkingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::WorkoutTogether>{
    EventKind::WorkingOutTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::SwimTogether>{EventKind::SwimmingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::ScubaDiveTogether>{
    EventKind::ScubaDivingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::SurfTogether>{EventKind::SurfingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::WindsurfTogether>{
    EventKind::WindsurfingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::CycleTogether>{EventKind::CyclingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::HikeTogether>{EventKind::HikingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::SkiTogether>{EventKind::SkiingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::DanceTogether>{EventKind::DancingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::AdventureTogether>{
    EventKind::AdventuringTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::PlayWithFireTogether>{
    EventKind::PlayingWithFireTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::SingTogether>{EventKind::SingingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::SkinnyDipTogether>{
    EventKind::SkinnyDippingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::FreeDiveTogether>{
    EventKind::FreeDivingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::SurfNakedTogether>{
    EventKind::NakedSurfingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::CommitCrimeTogether>{
    EventKind::CommittingCrimeTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::FishTogether>{EventKind::FishingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::RideHorseNakedTogether>{
    EventKind::NakedHorseRidingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::YogaNakedTogether>{
    EventKind::NakedYogaTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::HikeNakedTogether>{
    EventKind::NakedHikingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::SkiNakedTogether>{
    EventKind::NakedSkiingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::HotSpringNakedTogether>{
    EventKind::NakedHotSpringTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::DanceNakedTogether>{
    EventKind::NakedDancingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::MassageTogether>{
    EventKind::MassagingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::MassageNakedTogether>{
    EventKind::NakedMassagingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::DiscoTogether>{EventKind::DiscoTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::RockClimbTogether>{
    EventKind::RockClimbingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::MushroomTogether>{
    EventKind::EatingMushroomsTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::SunbatheTogether>{
    EventKind::SunbathingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::ViewHouseTogether>{
    EventKind::HouseViewingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::HotpotTogether>{
    EventKind::EatingHotpotTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::HighSpeedRailTogether>{
    EventKind::OnHighSpeedRailTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::TreatMeal>{EventKind::EatingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::AskTreatMeal>{EventKind::EatingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::TreatMilkTea>{
    EventKind::DrinkingMilkTeaTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::AskTreatMilkTea>{
    EventKind::DrinkingMilkTeaTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::CookTogether>{EventKind::CookingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::SparTogether>{EventKind::SparringTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::QuarrelTogether>{
    EventKind::QuarrelingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::BuyCarTogether>{EventKind::CarBuyingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::CampTogether>{EventKind::CampingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::BbqTogether>{EventKind::BarbecuingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::HuntTogether>{EventKind::HuntingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::FarmTogether>{EventKind::FarmingTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::CatchFishTogether>{
    EventKind::CatchingFishTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::CatchFishNakedTogether>{
    EventKind::NakedCatchingFishTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::SeafoodTogether>{
    EventKind::EatingSeafoodTogether};
template <>
constexpr std::optional<EventKind> PLACES<UserAction::CustomTogether>{EventKind::CustomTogether};

constexpr std::array<AffinityLine, 0> NO_LINES{};
constexpr std::array<AffinityLine, 1> BOND_LINE{AffinityLine::Bond};
constexpr std::array<AffinityLine, 1> CHEMISTRY_LINE{AffinityLine::Chemistry};
constexpr std::array<AffinityLine, 2> BOTH_LINES{AffinityLine::Bond, AffinityLine::Chemistry};

// A struct variant of an externally tagged enum: its payload reads as a struct, object or array.
Event::UserMessage read_user_message(const Json& j) {
  return read_struct(j, [](Fields& fields) {
    return Event::UserMessage{
        .content = fields.required<std::string>("content"),
        .message_id = fields.required<Uuid>("message_id"),
        .prompt_traits = fields.defaulted<std::vector<PromptTrait>>("prompt_traits", {}),
        .audit = fields.defaulted_option<LlmAudit>("audit"),
        .tier = fields.defaulted_option<std::string>("tier"),
        .memory_scope = fields.defaulted<MemoryScope>("memory_scope", MemoryScope_default()),
        .affinity_scope = fields.defaulted<AffinityScope>("affinity_scope", AffinityScope::bond()),
        .quote = fields.defaulted_option<QuotedMessage>("quote"),
        .action = fields.defaulted_option<UserAction>("action"),
        .outfit = fields.defaulted_option<std::string>("outfit"),
        .fkk = fields.defaulted<bool>("fkk", false),
    };
  });
}

} // namespace

void to_json(Json& j, const Event& value) {
  std::visit(overloaded{
                 [&j](const Event::UserMessage& message) {
                   Json body = Json::object();
                   body["content"] = message.content;
                   body["message_id"] = message.message_id;
                   body["prompt_traits"] = message.prompt_traits;
                   body["audit"] = message.audit;
                   body["tier"] = message.tier;
                   body["memory_scope"] = message.memory_scope;
                   body["affinity_scope"] = message.affinity_scope;
                   body["quote"] = message.quote;
                   body["action"] = message.action;
                   body["outfit"] = message.outfit;
                   body["fkk"] = message.fkk;
                   j = Json::object();
                   j["UserMessage"] = std::move(body);
                 },
                 [&j](const Event::ProactiveTrigger&) { j = "ProactiveTrigger"; },
                 [&j](const Event::AppOpen&) { j = "AppOpen"; },
             },
             value.value);
}

// Externally tagged, as `SideClothing` is: a unit variant is its name, or a single-key object
// holding null; a struct variant is a single-key object holding its fields.
void from_json(const Json& j, Event& value) {
  if (j.is_string()) {
    const std::string& wire = string_value(j);
    if (wire == "ProactiveTrigger") {
      value = Event{Event::ProactiveTrigger{}};
    } else if (wire == "AppOpen") {
      value = Event{Event::AppOpen{}};
    } else if (wire == "UserMessage") {
      bad_value(j, "invalid type: unit variant, expected struct variant");
    } else {
      bad_value(j, "unknown variant `" + wire + "`");
    }
    return;
  }
  if (!j.is_object()) {
    bad_type(j, "string or object");
  }
  if (j.size() != 1) {
    bad_value(j, "invalid value: map, expected map with a single key");
  }
  const std::string& wire = j.begin().key();
  const Json& content = j.begin().value();
  if (wire == "UserMessage") {
    value = Event{read_user_message(content)};
    return;
  }
  if (wire != "ProactiveTrigger" && wire != "AppOpen") {
    bad_value(j, "unknown variant `" + wire + "`");
  }
  // A unit variant carries a unit: JSON null.
  if (!content.is_null()) {
    bad_type(content, "null");
  }
  value = wire == "ProactiveTrigger" ? Event{Event::ProactiveTrigger{}} : Event{Event::AppOpen{}};
}

bool speaks_emotionally(const UserAction& self) {
  const auto placed = group(self);
  return placed == ActionGroup::Nude || placed == ActionGroup::Sex ||
         holds_any<UserAction::FrenchKiss, UserAction::Tease, UserAction::HugFromBehind,
                   UserAction::Touch, UserAction::Strip, UserAction::AskStrip, UserAction::Propose,
                   UserAction::BreakUp, UserAction::Threaten, UserAction::Tip,
                   UserAction::QuarrelTogether>(self.value);
}

std::optional<ActionGroup> together_group(const UserAction& self) {
  const auto kind = together_kind(self);
  if (!kind) {
    return std::nullopt;
  }
  return together_group(*kind);
}

std::optional<ActionGroup> group(const UserAction& self) {
  if (const auto* ask = std::get_if<UserAction::AskWear>(&self.value)) {
    return ask->style ? group(*ask->style) : ActionGroup::General;
  }
  if (std::holds_alternative<UserAction::AskWearAccessory>(self.value)) {
    return ActionGroup::General;
  }
  return together_group(self);
}

std::optional<StatusAsk> status_ask(const UserAction& self) {
  if (std::holds_alternative<UserAction::Propose>(self.value)) {
    return StatusAsk::Propose;
  }
  if (std::holds_alternative<UserAction::BreakUp>(self.value)) {
    return StatusAsk::BreakUp;
  }
  return std::nullopt;
}

std::optional<EventKind> together_kind(const UserAction& self) {
  return std::visit(
      [](const auto& variant) { return PLACES<std::remove_cvref_t<decltype(variant)>>; },
      self.value);
}

std::optional<Undress> fkk_undress(const UserAction& self, bool fkk, bool romance_compatible) {
  if (const auto* ask = std::get_if<UserAction::AskWear>(&self.value)) {
    const bool ignores_fkk = ask->style == WearStyle::Topless || ask->style == WearStyle::Leaf;
    if (fkk && romance_compatible && !ignores_fkk) {
      return Undress::Half;
    }
    return std::nullopt;
  }
  const auto kind = together_kind(self);
  if (!kind) {
    return std::nullopt;
  }
  return undressed_by_fkk(*kind, fkk, romance_compatible);
}

std::span<const AffinityLine> refusal_lines(const UserAction& self) {
  if (holds_any<UserAction::Tip, UserAction::Bluff, UserAction::Threaten, UserAction::Trick,
                UserAction::Propose, UserAction::BreakUp, UserAction::Challenge, UserAction::Bet,
                UserAction::PlayMahjong, UserAction::PlayPoker, UserAction::ChallengeCooking,
                UserAction::Date, UserAction::QuarrelTogether>(self.value)) {
    return NO_LINES;
  }
  if (holds_any<UserAction::Give, UserAction::Gift>(self.value)) {
    return BOND_LINE;
  }
  // A named passion act (spec 2026-11-27-passion-group-design.md §6).
  if (const auto* sex = std::get_if<UserAction::SexTogether>(&self.value);
      sex != nullptr && sex->name) {
    return BOTH_LINES;
  }
  if (group(self) == ActionGroup::Thrill) {
    return BOND_LINE;
  }
  if (std::ranges::find(OUTDOOR_ACTIONS, self) != OUTDOOR_ACTIONS.end()) {
    return BOND_LINE;
  }
  if (const auto kind = together_kind(self)) {
    if (const auto counterpart = clothed_counterpart(*kind)) {
      const bool outdoor = std::ranges::any_of(OUTDOOR_ACTIONS, [&counterpart](const auto& o) {
        return together_kind(o) == counterpart;
      });
      if (outdoor) {
        return BOTH_LINES;
      }
    }
  }
  return CHEMISTRY_LINE;
}

ActionGroup group(WearStyle self) {
  if (self == WearStyle::Underwear || self == WearStyle::Towel || self == WearStyle::Leaves ||
      self == WearStyle::Leaf || self == WearStyle::NakedApron) {
    return ActionGroup::Nude;
  }
  if (self == WearStyle::Lingerie || self == WearStyle::SexyPajamas) {
    return ActionGroup::Sex;
  }
  if (self == WearStyle::Topless) {
    return ActionGroup::Thrill;
  }
  return ActionGroup::General;
}

bool kept_in(WearStyle self, EventKind kind) {
  using enum EventKind;
  if (self == WearStyle::Swimsuit || self == WearStyle::Towel) {
    return kind == SwimmingTogether || kind == SunbathingTogether || kind == ScubaDivingTogether ||
           kind == SurfingTogether || kind == WindsurfingTogether || kind == HotSpringTogether ||
           kind == SaunaTogether;
  }
  if (self == WearStyle::Bathrobe || self == WearStyle::Yukata) {
    return kind == HotSpringTogether || kind == SaunaTogether;
  }
  return false;
}

} // namespace eros::core
