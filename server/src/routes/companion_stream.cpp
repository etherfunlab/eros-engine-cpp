// SPDX-License-Identifier: MIT
#include "routes/companion_stream.hpp"

#include "dto.hpp"

#include "eros/core/debug_str.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/text.hpp"
#include "eros/core/types.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
namespace chat = store::repo::chat;
using core::UserAction;
using core::json::JsonReader;

// ── Wire names, each table in its enum's order ──────────────────────────────────────────────

constexpr std::array<std::string_view, 6> MEMORY_SCOPE_NAMES{
    "full", "neutral_and_relationship", "relationship_only", "neutral_only", "insights_only",
    "none",
};
constexpr std::array<std::string_view, 6> AFFINITY_AXIS_NAMES{
    "warmth", "trust", "intrigue", "intimacy", "patience", "tension",
};
constexpr std::array<std::string_view, 5> AFFINITY_SCOPE_NAMES{
    "full", "bond_and_chemistry", "bond", "chemistry", "none",
};
constexpr std::array<std::string_view, 3> STYLE_KEY_NAMES{"realistic", "semi_realistic", "anime"};
constexpr std::array<std::string_view, 42> GIVEN_ITEM_NAMES{
    "cigarette",
    "alcohol",
    "medicine",
    "food",
    "soft_drink",
    "tea",
    "coffee",
    "herb",
    "cuisine",
    "dessert",
    "soup",
    "ice_treat",
    "milk_tea",
    "watch",
    "gem",
    "gold",
    "camera",
    "cash",
    "antique",
    "artwork",
    "handmade",
    "credit_card",
    "flower",
    "jewelry",
    "car",
    "motorcycle",
    "boat",
    "horse",
    "bicycle",
    "sports_car",
    "off_road_vehicle",
    "truck",
    "necklace",
    "handbag",
    "book",
    "knife",
    "gun",
    "instrument",
    "cassette",
    "cd",
    "vinyl",
    "shoes",
};
constexpr std::array<std::string_view, 2> ITEM_KIND_NAMES{"item", "clothing"};
constexpr std::array<std::string_view, 2> PARTY_NAMES{"user", "persona"};
constexpr std::array<std::string_view, 2> DATE_DURATION_NAMES{"short", "mid"};
constexpr std::array<std::string_view, 9> ACCESSORY_NAMES{
    "mask",  "necklace",  "earrings", "lipstick",       "shoes",
    "socks", "stockings", "hat",      "tattoo_sticker",
};
constexpr std::array<std::string_view, 4> SIDE_CLOTHING_NAMES{
    "full_naked",
    "half_naked",
    "custom",
    "custom_base64",
};
constexpr std::array<std::string_view, 97> USER_ACTION_KIND_NAMES{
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
static_assert(USER_ACTION_KIND_NAMES.size() == std::variant_size_v<decltype(UserAction::value)>);

// A fieldless enum serde derives, read through its table of wire names.
template <class E, std::size_t N>
E read_enum(JsonReader& r, const std::array<std::string_view, N>& names) {
  return static_cast<E>(r.read_unit_variant(names));
}

template <class E, std::size_t N>
std::optional<E> read_optional_enum(JsonReader& r, const std::array<std::string_view, N>& names) {
  return dto::optional(r, [&](JsonReader& v) { return read_enum<E>(v, names); });
}

template <class E, std::size_t N>
core::Value name_of(E value, const std::array<std::string_view, N>& names) {
  return core::Value(std::string{names.at(static_cast<std::size_t>(value))});
}

std::optional<std::string> read_optional_string(JsonReader& r) {
  return dto::optional(r, [](JsonReader& v) { return v.read_string(); });
}

std::optional<bool> read_optional_bool(JsonReader& r) {
  return dto::optional(r, [](JsonReader& v) { return v.read_bool(); });
}

template <class T> core::Value or_null(const std::optional<T>& value) {
  return value ? core::Value(*value) : core::Value(nullptr);
}

// An untagged enum's variants, tried in order on the buffered value; none when no variant takes
// it.
template <class T, class... Reads>
std::optional<T> first_variant(std::string_view content, Reads... reads) {
  const auto attempt = [content](auto read) -> std::optional<T> {
    JsonReader sub(content, JsonReader::Source::Str, {.raw_value_key = false});
    try {
      return T{.value = read(sub)};
    } catch (const core::json::DecodeFailure&) {
      return std::nullopt;
    }
  };
  std::optional<T> out;
  const auto next = [&](auto read) {
    if (!out) {
      out = attempt(read);
    }
  };
  (next(reads), ...);
  return out;
}

// ── The action's parts ───────────────────────────────────────────────────────────────────────

SideClothingDto read_side_clothing(JsonReader& r) {
  const JsonReader::Variant variant = r.begin_variant(SIDE_CLOTHING_NAMES);
  SideClothingDto out{.kind = static_cast<SideClothingDto::Kind>(variant.index), .text = {}};
  if (out.kind == SideClothingDto::Kind::Custom ||
      out.kind == SideClothingDto::Kind::CustomBase64) {
    if (!variant.has_payload) {
      r.fail_unplaced("invalid type: unit variant, expected newtype variant");
    }
    out.text = r.read_string();
  } else {
    r.unit_variant(variant);
  }
  r.end_variant(variant);
  return out;
}

ClothingSidesDto read_clothing_sides(JsonReader& r) {
  static constexpr std::array<std::string_view, 2> kFields{"active", "passive"};
  static constexpr std::array kDefaults{true, true};
  std::optional<std::optional<SideClothingDto>> active;
  std::optional<std::optional<SideClothingDto>> passive;
  dto::read_struct(r, "struct ClothingSidesDto", kFields, kDefaults, true, [&](std::size_t i) {
    (i == 0 ? active : passive) = dto::optional(r, read_side_clothing);
  });
  return ClothingSidesDto{
      .active = active.value_or(std::nullopt),
      .passive = passive.value_or(std::nullopt),
  };
}

RemainClothingDto read_remain_clothing(JsonReader& r) {
  const std::string_view content = r.buffer_value();
  auto remain = first_variant<RemainClothingDto>(
      content, [](JsonReader& sub) { return sub.read_bool(); }, read_clothing_sides);
  if (!remain) {
    r.fail_unplaced("data did not match any variant of untagged enum RemainClothingDto");
  }
  return std::move(*remain);
}

core::Value to_value(const SideClothingDto& side) {
  switch (side.kind) {
  case SideClothingDto::Kind::FullNaked:
    return std::string{"full_naked"};
  case SideClothingDto::Kind::HalfNaked:
    return std::string{"half_naked"};
  case SideClothingDto::Kind::Custom:
    return core::Value{{"custom", side.text}};
  case SideClothingDto::Kind::CustomBase64:
    break;
  }
  return core::Value{{"custom_base64", side.text}};
}

core::Value to_value(const RemainClothingDto& remain) {
  if (const bool* flag = std::get_if<bool>(&remain.value)) {
    return *flag;
  }
  const auto& sides = std::get<ClothingSidesDto>(remain.value);
  core::Value out = core::Value::object();
  if (sides.active) {
    out["active"] = to_value(*sides.active);
  }
  if (sides.passive) {
    out["passive"] = to_value(*sides.passive);
  }
  return out;
}

UserActionDto read_user_action(JsonReader& r) {
  static constexpr std::array<std::string_view, 18> kFields{
      "type",
      "item",
      "kind",
      "name",
      "style",
      "name_base64",
      "active",
      "remain_clothing",
      "ignore_orientation",
      "protection",
      "quantity",
      "text",
      "amount_usd",
      "duration",
      "place",
      "content",
      "fkk",
      "accessory",
  };
  static constexpr std::array kDefaults{
      false, true, true, true, true, true, true, true, true,
      true,  true, true, true, true, true, true, true, true,
  };
  std::optional<UserActionKind> kind;
  UserActionDto out;
  dto::read_struct(r, "struct UserActionDto", kFields, kDefaults, false, [&](std::size_t i) {
    switch (i) {
    case 0:
      kind = read_enum<UserActionKind>(r, USER_ACTION_KIND_NAMES);
      break;
    case 1:
      out.item = read_optional_enum<GivenItemDto>(r, GIVEN_ITEM_NAMES);
      break;
    case 2:
      out.item_kind = read_optional_enum<ItemKindDto>(r, ITEM_KIND_NAMES);
      break;
    case 3:
      out.name = read_optional_string(r);
      break;
    case 4:
      out.style = read_optional_string(r);
      break;
    case 5:
      out.name_base64 = read_optional_string(r);
      break;
    case 6:
      out.active = read_optional_enum<PartyDto>(r, PARTY_NAMES);
      break;
    case 7:
      out.remain_clothing = dto::optional(r, read_remain_clothing);
      break;
    case 8:
      out.ignore_orientation = read_optional_bool(r);
      break;
    case 9:
      out.protection = read_optional_bool(r);
      break;
    case 10:
      out.quantity = dto::optional(r, [](JsonReader& v) { return v.read_u32(); });
      break;
    case 11:
      out.text = read_optional_string(r);
      break;
    case 12:
      out.amount_usd = dto::optional(r, [](JsonReader& v) { return v.read_f64(); });
      break;
    case 13:
      out.duration = read_optional_enum<DateDurationDto>(r, DATE_DURATION_NAMES);
      break;
    case 14:
      out.place = read_optional_string(r);
      break;
    case 15:
      out.content = read_optional_string(r);
      break;
    case 16:
      out.fkk = read_optional_bool(r);
      break;
    default:
      out.accessory = read_optional_enum<AccessoryDto>(r, ACCESSORY_NAMES);
      break;
    }
  });
  if (!kind) {
    r.missing_field("type");
  }
  out.kind = *kind;
  return out;
}

ImageReplyParams read_image_params(JsonReader& r) {
  static constexpr std::array<std::string_view, 4> kFields{
      "force",
      "style",
      "aspect_ratio",
      "prompt_variant",
  };
  static constexpr std::array kDefaults{true, true, true, true};
  ImageReplyParams out;
  dto::read_struct(r, "struct ImageReplyParams", kFields, kDefaults, false, [&](std::size_t i) {
    switch (i) {
    case 0:
      out.force = r.read_bool();
      break;
    case 1:
      out.style = read_optional_enum<llm::model_config::StyleKey>(r, STYLE_KEY_NAMES);
      break;
    case 2:
      out.aspect_ratio = read_optional_string(r);
      break;
    default:
      out.prompt_variant = read_optional_string(r);
      break;
    }
  });
  return out;
}

AffinityScopeDto read_affinity_scope(JsonReader& r) {
  const std::string_view content = r.buffer_value();
  auto scope = first_variant<AffinityScopeDto>(
      content,
      [](JsonReader& sub) { return read_enum<AffinityScopeName>(sub, AFFINITY_SCOPE_NAMES); },
      [](JsonReader& sub) {
        sub.begin_array("a sequence");
        std::vector<core::AffinityAxis> axes;
        while (sub.next_element()) {
          axes.push_back(read_enum<core::AffinityAxis>(sub, AFFINITY_AXIS_NAMES));
        }
        return axes;
      });
  if (!scope) {
    r.fail_unplaced("data did not match any variant of untagged enum AffinityScopeDto");
  }
  return std::move(*scope);
}

// ── Validation helpers ───────────────────────────────────────────────────────────────────────

// `char::is_control`: the C0 and C1 controls and DEL.
bool is_control(char32_t c) { return c < 0x20 || (c >= 0x7F && c <= 0x9F); }

// A control, or the line and paragraph separators.
bool breaks_line(std::string_view text) {
  std::size_t pos = 0;
  while (pos < text.size()) {
    const char32_t c = core::next_char(text, pos);
    if (is_control(c) || c == U'\u2028' || c == U'\u2029') {
      return true;
    }
  }
  return false;
}

AppError unprocessable(std::string message, std::string_view user_message) {
  return AppError::stream_pre(StreamPreError{
      .status = 422,
      .code = "unprocessable",
      .message = std::move(message),
      .user_message = std::string{user_message},
      .original_user_message_id = std::nullopt,
  });
}

AppError invalid_payload(std::string message) {
  return AppError::stream_pre(StreamPreError{
      .status = 400,
      .code = "invalid_payload",
      .message = std::move(message),
      .user_message = "请求无效",
      .original_user_message_id = std::nullopt,
  });
}

// `free_text`: trimmed, `1..=max` characters, no line-break or control character.
std::expected<std::optional<std::string>, std::string>
free_text(const std::optional<std::string>& raw, std::string_view field, std::size_t max) {
  if (!raw) {
    return std::nullopt;
  }
  const std::string_view t = core::trim(*raw);
  const std::size_t n = core::char_count(t);
  if (n == 0 || n > max) {
    return std::unexpected(std::format("action.{} must be 1..={} chars after trim", field, max));
  }
  if (breaks_line(t)) {
    return std::unexpected(
        std::format("action.{} must not contain line-break or control characters", field));
  }
  return std::string{t};
}

// base64 0.22.1's `STANDARD` decode: the standard alphabet, padding required and canonical, and the
// bits past the last byte zero.
std::optional<std::string> decode_standard_base64(std::string_view input) {
  const auto value_of = [](char c) -> int {
    if (c >= 'A' && c <= 'Z') {
      return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
      return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
      return c - '0' + 52;
    }
    if (c == '+') {
      return 62;
    }
    if (c == '/') {
      return 63;
    }
    return -1;
  };
  if (input.size() % 4 != 0) {
    return std::nullopt;
  }
  std::size_t padding = 0;
  while (padding < input.size() && padding < 2 && input[input.size() - 1 - padding] == '=') {
    ++padding;
  }
  const std::size_t symbols = input.size() - padding;
  std::string out;
  std::uint32_t buffer = 0;
  int bits = 0;
  for (std::size_t i = 0; i < symbols; ++i) {
    const int v = value_of(input[i]);
    if (v < 0) {
      return std::nullopt;
    }
    buffer = (buffer << 6U) | static_cast<std::uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out += static_cast<char>((buffer >> static_cast<unsigned>(bits)) & 0xFFU);
    }
  }
  // A last group of one symbol cannot hold a byte; the leftover bits must be zero.
  if (symbols % 4 == 1 || (buffer & ((1U << static_cast<unsigned>(bits)) - 1U)) != 0) {
    return std::nullopt;
  }
  return out;
}

// The act of a `sex_together` from base64: STANDARD, then UTF-8 text.
std::expected<std::string, std::string> decoded(std::string_view b64, std::string_view field) {
  auto bytes = decode_standard_base64(core::trim(b64));
  if (!bytes) {
    return std::unexpected(std::format("action.{} must be base64", field));
  }
  if (!core::is_valid_utf8(*bytes)) {
    return std::unexpected(std::format("action.{} must decode to UTF-8 text", field));
  }
  return std::move(*bytes);
}

// A dance action's style and, for `custom`, its name.
template <class Action> std::expected<UserAction, std::string> dance(const UserActionDto& dto) {
  std::optional<core::DanceStyle> style;
  if (dto.style) {
    style = core::DanceStyle_parse(*dto.style);
    if (!style) {
      return std::unexpected(
          std::format("action.style is not a dance style: {}", core::json::debug_str(*dto.style)));
    }
  }
  auto name = free_text(dto.name, "name", MAX_ACTION_NAME_CHARS);
  if (!name) {
    return std::unexpected(std::move(name.error()));
  }
  if (style == core::DanceStyle::Custom) {
    if (!*name) {
      return std::unexpected(std::string{"action.name is required with style \"custom\""});
    }
  } else if (*name) {
    return std::unexpected(std::string{"action.name goes with style \"custom\" only"});
  }
  return UserAction{.value = Action{.style = style, .name = std::move(*name)}};
}

// An `ask_wear`'s style and, for `custom`, its name.
std::expected<UserAction, std::string> wear(const UserActionDto& dto) {
  std::optional<core::WearStyle> style;
  if (dto.style) {
    style = core::WearStyle_parse(*dto.style);
    if (!style) {
      return std::unexpected(
          std::format("action.style is not a wear style: {}", core::json::debug_str(*dto.style)));
    }
  }
  auto name = free_text(dto.name, "name", MAX_ACTION_NAME_CHARS);
  if (!name) {
    return std::unexpected(std::move(name.error()));
  }
  if (style == core::WearStyle::Custom) {
    if (!*name) {
      return std::unexpected(std::string{"action.name is required with style \"custom\""});
    }
  } else if (*name) {
    return std::unexpected(std::string{"action.name goes with style \"custom\" only"});
  }
  return UserAction{.value = UserAction::AskWear{.style = style, .name = std::move(*name)}};
}

std::expected<core::SideClothing, std::string> side(const SideClothingDto& s) {
  const auto custom = [](std::string_view text,
                         std::string_view field) -> std::expected<core::SideClothing, std::string> {
    auto t = free_text(std::string{text}, field, MAX_ACTION_TEXT_CHARS);
    if (!t) {
      return std::unexpected(std::move(t.error()));
    }
    return core::SideClothing{.value = core::SideClothing::Custom{._0 = t->value_or("")}};
  };
  switch (s.kind) {
  case SideClothingDto::Kind::FullNaked:
    return core::SideClothing{.value = core::SideClothing::FullNaked{}};
  case SideClothingDto::Kind::HalfNaked:
    return core::SideClothing{.value = core::SideClothing::HalfNaked{}};
  case SideClothingDto::Kind::Custom:
    return custom(s.text, "remain_clothing.custom");
  case SideClothingDto::Kind::CustomBase64:
    break;
  }
  auto text = decoded(s.text, "remain_clothing.custom_base64");
  if (!text) {
    return std::unexpected(std::move(text.error()));
  }
  return custom(*text, "remain_clothing.custom_base64");
}

std::expected<UserAction, std::string> sex_together(const UserActionDto& dto) {
  std::optional<std::string> name;
  if (dto.name && dto.name_base64) {
    return std::unexpected(std::string{"action.name and action.name_base64 are exclusive"});
  }
  if (dto.name) {
    auto t = free_text(dto.name, "name", MAX_ACTION_TEXT_CHARS);
    if (!t) {
      return std::unexpected(std::move(t.error()));
    }
    name = std::move(*t);
  } else if (dto.name_base64) {
    auto text = decoded(*dto.name_base64, "name_base64");
    if (!text) {
      return std::unexpected(std::move(text.error()));
    }
    auto t = free_text(std::move(*text), "name_base64", MAX_ACTION_TEXT_CHARS);
    if (!t) {
      return std::unexpected(std::move(t.error()));
    }
    name = std::move(*t);
  }
  core::RemainClothing remain_clothing;
  if (dto.remain_clothing) {
    if (const bool* flag = std::get_if<bool>(&dto.remain_clothing->value)) {
      remain_clothing.value = core::RemainClothing::Flag{._0 = *flag};
    } else {
      const auto& sides = std::get<ClothingSidesDto>(dto.remain_clothing->value);
      core::RemainClothing::Sides out;
      if (sides.active) {
        auto active = side(*sides.active);
        if (!active) {
          return std::unexpected(std::move(active.error()));
        }
        out.active = std::move(*active);
      }
      if (sides.passive) {
        auto passive = side(*sides.passive);
        if (!passive) {
          return std::unexpected(std::move(passive.error()));
        }
        out.passive = std::move(*passive);
      }
      remain_clothing.value = std::move(out);
    }
  }
  return UserAction{
      .value =
          UserAction::SexTogether{
              .name = std::move(name),
              .active = dto.active,
              .remain_clothing = std::move(remain_clothing),
              .ignore_orientation = dto.ignore_orientation.value_or(false),
              .protection = dto.protection.value_or(true),
          },
  };
}

// The required text of `custom` and `custom_together`.
std::expected<std::string, std::string> required_text(const UserActionDto& dto,
                                                      std::string_view kind) {
  auto t = free_text(dto.text, "text", MAX_ACTION_TEXT_CHARS);
  if (!t) {
    return std::unexpected(std::move(t.error()));
  }
  if (!*t) {
    return std::unexpected(std::format("action.text is required for {}", kind));
  }
  return std::move(**t);
}

// The action of a kind without fields: the alternative of `UserAction` at the kind's index.
template <std::size_t... I>
UserAction unit_action(std::size_t index, std::index_sequence<I...> /*indices*/) {
  UserAction out;
  const auto pick = [&]<std::size_t J> {
    if (index == J) {
      out.value.emplace<J>();
    }
  };
  (pick.template operator()<I>(), ...);
  return out;
}

std::expected<UserAction, std::string> action_of(const UserActionDto& dto) {
  using Kind = UserActionKind;
  switch (dto.kind) {
  case Kind::Give: {
    if (!dto.item) {
      return std::unexpected(std::string{"action.item is required for give"});
    }
    if (*dto.item == core::GivenItem::Cash) {
      return std::unexpected(std::string{"action.item cash is not accepted; use tip"});
    }
    const std::uint32_t quantity = dto.quantity.value_or(1);
    if (quantity < 1 || quantity > MAX_ACTION_QUANTITY) {
      return std::unexpected(std::format("action.quantity must be 1..={}", MAX_ACTION_QUANTITY));
    }
    auto name = free_text(dto.name, "name", MAX_ACTION_NAME_CHARS);
    if (!name) {
      return std::unexpected(std::move(name.error()));
    }
    return UserAction{
        .value =
            UserAction::Give{
                .item = *dto.item,
                .name = std::move(*name),
                .quantity = static_cast<std::uint8_t>(quantity),
            },
    };
  }
  case Kind::AskDancing:
    return dance<UserAction::AskDancing>(dto);
  case Kind::DanceTogether:
    return dance<UserAction::DanceTogether>(dto);
  case Kind::DanceNakedTogether:
    return dance<UserAction::DanceNakedTogether>(dto);
  case Kind::AskWear:
    return wear(dto);
  case Kind::AskWearAccessory:
    if (dto.name) {
      return std::unexpected(std::string{"action.name is not for ask_wear_accessory"});
    }
    if (!dto.accessory) {
      return std::unexpected(std::string{"action.accessory is required for ask_wear_accessory"});
    }
    return UserAction{.value = UserAction::AskWearAccessory{.accessory = *dto.accessory}};
  case Kind::SexTogether:
    return sex_together(dto);
  case Kind::CustomTogether: {
    auto text = required_text(dto, "custom_together");
    if (!text) {
      return std::unexpected(std::move(text.error()));
    }
    return UserAction{.value = UserAction::CustomTogether{.text = std::move(*text)}};
  }
  case Kind::Custom: {
    auto text = required_text(dto, "custom");
    if (!text) {
      return std::unexpected(std::move(text.error()));
    }
    return UserAction{.value = UserAction::Custom{.text = std::move(*text)}};
  }
  case Kind::Tip: {
    if (!dto.amount_usd) {
      return std::unexpected(std::string{"action.amount_usd is required for tip"});
    }
    const double amount_usd = *dto.amount_usd;
    if (!std::isfinite(amount_usd) || amount_usd <= 0.0 || amount_usd > MAX_TIP_USD) {
      // `{MAX_TIP_USD}` is the float's Display: `1000000000`.
      return std::unexpected(
          std::string{"action.amount_usd must be a finite value in (0, 1000000000]"});
    }
    return UserAction{.value = UserAction::Tip{.amount_usd = amount_usd}};
  }
  case Kind::Gift: {
    if (!dto.item_kind) {
      return std::unexpected(std::string{"action.kind is required for gift"});
    }
    if (!dto.name) {
      return std::unexpected(std::string{"action.name is required for gift"});
    }
    auto name = item_name(*dto.name, "action.name");
    if (!name) {
      return std::unexpected(std::move(name.error()));
    }
    return UserAction{.value = UserAction::Gift{.kind = *dto.item_kind, .name = std::move(*name)}};
  }
  case Kind::Date: {
    if (!dto.duration) {
      return std::unexpected(std::string{"action.duration is required for date"});
    }
    auto place = free_text(dto.place, "place", MAX_DATE_PLACE_CHARS);
    if (!place) {
      return std::unexpected(std::move(place.error()));
    }
    if (!*place) {
      return std::unexpected(std::string{"action.place is required for date"});
    }
    auto content = free_text(dto.content, "content", MAX_DATE_CONTENT_CHARS);
    if (!content) {
      return std::unexpected(std::move(content.error()));
    }
    if (!*content) {
      return std::unexpected(std::string{"action.content is required for date"});
    }
    return UserAction{
        .value =
            UserAction::Date{
                .duration = *dto.duration,
                .place = std::move(**place),
                .content = std::move(**content),
            },
    };
  }
  default:
    return unit_action(static_cast<std::size_t>(dto.kind),
                       std::make_index_sequence<USER_ACTION_KIND_NAMES.size()>{});
  }
}

} // namespace

// ── Public ───────────────────────────────────────────────────────────────────────────────────

std::expected<std::string, std::string> item_name(std::string_view raw, std::string_view field) {
  const std::string_view t = core::trim(raw);
  const std::size_t n = core::char_count(t);
  if (n == 0 || n > MAX_ITEM_NAME_CHARS) {
    return std::unexpected(
        std::format("{} must be 1..={} chars after trim", field, MAX_ITEM_NAME_CHARS));
  }
  if (breaks_line(t)) {
    return std::unexpected(
        std::format("{} must not contain line-break or control characters", field));
  }
  return std::string{t};
}

std::expected<std::optional<std::string>, std::string>
validated_outfit(const std::optional<std::string>& raw) {
  if (!raw || core::trim(*raw).empty()) {
    return std::nullopt;
  }
  auto name = item_name(*raw, "outfit");
  if (!name) {
    return std::unexpected(std::move(name.error()));
  }
  return std::move(*name);
}

core::AffinityScope AffinityScopeDto::resolve() const {
  if (const auto* axes = std::get_if<std::vector<core::AffinityAxis>>(&value)) {
    return core::AffinityScope::from_axes(*axes);
  }
  switch (std::get<AffinityScopeName>(value)) {
  case AffinityScopeName::Full:
  case AffinityScopeName::BondAndChemistry:
    // bond (warmth, intimacy, tension) and chemistry (trust, intrigue, patience) cover all six.
    return core::AffinityScope::full();
  case AffinityScopeName::Bond:
    return core::AffinityScope::bond();
  case AffinityScopeName::Chemistry:
    return core::AffinityScope::chemistry();
  case AffinityScopeName::None:
    break;
  }
  return core::AffinityScope::none();
}

core::Value to_value(const AffinityScopeDto& dto) {
  if (const auto* axes = std::get_if<std::vector<core::AffinityAxis>>(&dto.value)) {
    core::Value out = core::Value::array();
    for (const core::AffinityAxis axis : *axes) {
      out.push_back(name_of(axis, AFFINITY_AXIS_NAMES));
    }
    return out;
  }
  return name_of(std::get<AffinityScopeName>(dto.value), AFFINITY_SCOPE_NAMES);
}

core::Value to_value(const ImageReplyParams& params) {
  return core::Value{
      {"force", params.force},
      {"style", params.style ? name_of(*params.style, STYLE_KEY_NAMES) : core::Value(nullptr)},
      {"aspect_ratio", or_null(params.aspect_ratio)},
      {"prompt_variant", or_null(params.prompt_variant)},
  };
}

std::expected<core::UserAction, std::string> UserActionDto::to_core() const {
  if (style && kind != UserActionKind::AskDancing && kind != UserActionKind::DanceTogether &&
      kind != UserActionKind::DanceNakedTogether && kind != UserActionKind::AskWear) {
    return std::unexpected(std::string{
        "action.style is only for ask_dancing, dance_together, dance_naked_together and ask_wear"});
  }
  if (accessory && kind != UserActionKind::AskWearAccessory) {
    return std::unexpected(std::string{"action.accessory is only for ask_wear_accessory"});
  }
  auto action = action_of(*this);
  if (!action) {
    return action;
  }
  if (fkk && !core::together_kind(*action) &&
      !std::holds_alternative<UserAction::AskWear>(action->value)) {
    return std::unexpected(std::string{"action.fkk is only for together actions and ask_wear"});
  }
  return action;
}

// `skip_serializing_if = "Option::is_none"` on every field but `type`.
core::Value to_value(const UserActionDto& dto) {
  core::Value out = core::Value::object();
  out["type"] = name_of(dto.kind, USER_ACTION_KIND_NAMES);
  const auto put = [&out](std::string_view key, const auto& field, auto write) {
    if (field) {
      out[std::string{key}] = write(*field);
    }
  };
  const auto same = [](const auto& v) { return core::Value(v); };
  put("item", dto.item, [](GivenItemDto v) { return name_of(v, GIVEN_ITEM_NAMES); });
  put("kind", dto.item_kind, [](ItemKindDto v) { return name_of(v, ITEM_KIND_NAMES); });
  put("name", dto.name, same);
  put("style", dto.style, same);
  put("name_base64", dto.name_base64, same);
  put("active", dto.active, [](PartyDto v) { return name_of(v, PARTY_NAMES); });
  put("remain_clothing", dto.remain_clothing,
      [](const RemainClothingDto& v) { return to_value(v); });
  put("ignore_orientation", dto.ignore_orientation, same);
  put("protection", dto.protection, same);
  put("quantity", dto.quantity, same);
  put("text", dto.text, same);
  put("amount_usd", dto.amount_usd, same);
  put("duration", dto.duration, [](DateDurationDto v) { return name_of(v, DATE_DURATION_NAMES); });
  put("place", dto.place, same);
  put("content", dto.content, same);
  put("fkk", dto.fkk, same);
  put("accessory", dto.accessory, [](AccessoryDto v) { return name_of(v, ACCESSORY_NAMES); });
  return out;
}

std::optional<UserGender> read_user_gender(const std::optional<core::Value>& raw) {
  if (!raw || !raw->is_string()) {
    return std::nullopt;
  }
  const auto& s = raw->get_ref<const std::string&>();
  if (s == "male") {
    return UserGender::Male;
  }
  if (s == "female") {
    return UserGender::Female;
  }
  return std::nullopt;
}

std::string_view zh(UserGender gender) { return gender == UserGender::Male ? "男性" : "女性"; }

core::Value to_value(UserGender gender) {
  return std::string{gender == UserGender::Male ? "male" : "female"};
}

StreamSendRequest read_stream_send_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 18> kFields{
      "content",       "client_msg_id",  "prompt_traits", "audit",       "tier",
      "memory_scope",  "affinity_scope", "image_url",     "image",       "reply_to_message_id",
      "user_timezone", "user_country",   "user_region",   "user_gender", "action",
      "outfit",        "byok",           "character",
  };
  static constexpr std::array kDefaults{
      false, false, true, true, true, true, true, true, true,
      true,  true,  true, true, true, true, true, true, true,
  };
  std::optional<std::string> content;
  std::optional<std::string> client_msg_id;
  StreamSendRequest out;
  dto::read_struct(
      reader, "struct StreamSendRequest", kFields, kDefaults, false, [&](std::size_t i) {
        switch (i) {
        case 0:
          content = reader.read_string();
          break;
        case 1:
          client_msg_id = reader.read_string();
          break;
        case 2:
          out.prompt_traits = dto::optional(reader, [](JsonReader& r) {
            r.begin_array("a sequence");
            std::vector<PromptTraitDto> traits;
            while (r.next_element()) {
              traits.push_back(read_prompt_trait_dto(r));
            }
            return traits;
          });
          break;
        case 3:
          out.audit = dto::optional(reader, read_llm_audit_dto);
          break;
        case 4:
          out.tier = read_optional_string(reader);
          break;
        case 5:
          out.memory_scope = read_optional_enum<core::MemoryScope>(reader, MEMORY_SCOPE_NAMES);
          break;
        case 6:
          out.affinity_scope = dto::optional(reader, read_affinity_scope);
          break;
        case 7:
          out.image_url = read_optional_string(reader);
          break;
        case 8:
          out.image = dto::optional(reader, read_image_params);
          break;
        case 9:
          out.reply_to_message_id = dto::optional(reader, core::json::read_uuid);
          break;
        case 10:
          out.user_timezone = read_optional_string(reader);
          break;
        case 11:
          out.user_country = read_optional_string(reader);
          break;
        case 12:
          out.user_region = read_optional_string(reader);
          break;
        case 13:
          out.user_gender = dto::optional(reader, [](JsonReader& r) { return r.read_value(); });
          break;
        case 14:
          out.action = dto::optional(reader, read_user_action);
          break;
        case 15:
          out.outfit = read_optional_string(reader);
          break;
        case 16:
          out.byok = dto::optional(reader, byok::read_byok_request);
          break;
        default:
          out.character = read_optional_string(reader);
          break;
        }
      });
  if (!content) {
    reader.missing_field("content");
  }
  if (!client_msg_id) {
    reader.missing_field("client_msg_id");
  }
  out.content = std::move(*content);
  out.client_msg_id = std::move(*client_msg_id);
  return out;
}

bool image_url_is_valid(std::string_view url) {
  if (url.empty() || url.size() > MAX_IMAGE_URL_LEN) {
    return false;
  }
  std::size_t pos = 0;
  while (pos < url.size()) {
    if (core::is_whitespace(core::next_char(url, pos))) {
      return false;
    }
  }
  std::string_view rest;
  if (url.starts_with("https://")) {
    rest = url.substr(8);
  } else if (url.starts_with("http://")) {
    rest = url.substr(7);
  } else {
    return false;
  }
  return !rest.substr(0, rest.find_first_of("/?#")).empty();
}

std::expected<void, AppError> validate_payload(const StreamSendRequest& req) {
  // Content may be empty only when an image URL or an action is attached.
  if (req.content.empty() && !req.image_url && !req.action) {
    return std::unexpected(unprocessable("content must not be empty", "请输入一条消息"));
  }
  if (req.action) {
    if (auto action = req.action->to_core(); !action) {
      return std::unexpected(unprocessable(std::move(action.error()), "动作无效"));
    }
  }
  const auto outfit = validated_outfit(req.outfit);
  if (!outfit) {
    return std::unexpected(unprocessable(outfit.error(), "穿着无效"));
  }
  // An `ask_wear` dresses her by itself, and an `ask_wear_accessory` keeps what she wears: neither
  // takes a named outfit. A blank one reads as absent.
  if (req.action && *outfit) {
    if (req.action->kind == UserActionKind::AskWear) {
      return std::unexpected(unprocessable("action ask_wear takes no outfit", "动作无效"));
    }
    if (req.action->kind == UserActionKind::AskWearAccessory) {
      return std::unexpected(
          unprocessable("action ask_wear_accessory takes no outfit", "动作无效"));
    }
  }
  if (auto basics = validate_send_basics(req.content, req.client_msg_id, req.tier); !basics) {
    return basics;
  }
  if (req.image_url && !image_url_is_valid(*req.image_url)) {
    return std::unexpected(
        unprocessable(std::format("image_url must be an absolute http(s) URL with a host and <= {} "
                                  "chars",
                                  MAX_IMAGE_URL_LEN),
                      "图片链接无效"));
  }
  return validate_image_params(req.image);
}

std::expected<void, AppError> validate_send_basics(std::string_view content,
                                                   std::string_view client_msg_id,
                                                   const std::optional<std::string>& tier) {
  if (core::char_count(content) > MAX_CONTENT_CHARS) {
    return std::unexpected(unprocessable(std::format("content exceeds {} chars", MAX_CONTENT_CHARS),
                                         "消息过长，请缩短后重试"));
  }
  if (client_msg_id.size() < MIN_CLIENT_MSG_ID_LEN ||
      client_msg_id.size() > MAX_CLIENT_MSG_ID_LEN) {
    return std::unexpected(invalid_payload(std::format(
        "client_msg_id must be {}..={} chars", MIN_CLIENT_MSG_ID_LEN, MAX_CLIENT_MSG_ID_LEN)));
  }
  // ASCII graphic: no white space, no control, nothing past ASCII.
  if (!std::ranges::all_of(client_msg_id, [](char c) { return c > ' ' && c < 0x7F; })) {
    return std::unexpected(invalid_payload("client_msg_id must be ASCII printable, no whitespace"));
  }
  return validate_tier(tier);
}

std::expected<void, AppError> validate_image_params(const std::optional<ImageReplyParams>& image) {
  if (image && image->aspect_ratio && !aspect_ratio_supported(*image->aspect_ratio)) {
    return std::unexpected(unprocessable("unsupported aspect_ratio", "不支持的画幅比例"));
  }
  return {};
}

std::expected<void, AppError> validate_tier(const std::optional<std::string>& tier) {
  if (tier) {
    const bool ok =
        !tier->empty() && tier->size() <= MAX_TIER_LEN && std::ranges::all_of(*tier, [](char c) {
          return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        });
    if (!ok) {
      return std::unexpected(
          invalid_payload(std::format("tier must match [a-z0-9_]{{1,{}}}", MAX_TIER_LEN)));
    }
  }
  return {};
}

bool aspect_ratio_supported(std::string_view ar) {
  return ar == "1:1" || ar == "3:4" || ar == "4:3" || ar == "9:16" || ar == "16:9";
}

std::expected<void, AppError>
validate_image_capability(const StreamSendRequest& req,
                          const llm::model_config::ModelConfig& model_config) {
  if (req.image && req.image->force && !model_config.has_task("chat_image_prompt_compose")) {
    return std::unexpected(
        unprocessable("image.force requires [tasks.chat_image_prompt_compose] to be configured",
                      "该服务未启用图片回复"));
  }
  return {};
}

namespace {

AppError session_error(unsigned status, std::string_view code, std::string message,
                       std::string_view user_message) {
  return AppError::stream_pre(StreamPreError{
      .status = status,
      .code = code,
      .message = std::move(message),
      .user_message = std::string{user_message},
      .original_user_message_id = std::nullopt,
  });
}

asio::awaitable<std::expected<SendSession, AppError>>
resolve_session(AppState state, core::Uuid session_id, core::Uuid user_id, bool admit_activity) {
  auto found = co_await chat::get_session(state.pool, session_id);
  if (!found) {
    co_return std::unexpected(AppError::sqlx(found.error()));
  }
  if (!*found) {
    co_return std::unexpected(
        session_error(404, "session_not_found", "session not found", "会话不存在"));
  }
  chat::ChatSession session = std::move(**found);
  if (session.user_id != user_id) {
    co_return std::unexpected(
        session_error(403, "session_forbidden", "session not owned by JWT user", "无权访问该会话"));
  }
  // Channel-scoped: a send writes text-channel rows, so it must not reach a voice or group
  // session.
  const bool admitted =
      session.channel == "text" || (admit_activity && session.channel == "activity");
  if (!admitted) {
    std::string_view user_message = "会话类型不匹配";
    if (session.channel == "voice") {
      user_message = "该会话是语音会话";
    } else if (session.channel == "group") {
      user_message = "该会话是群聊";
    }
    co_return std::unexpected(session_error(
        409, "wrong_channel", std::format("session is a {}-channel session", session.channel),
        user_message));
  }
  if (!session.instance_id) {
    co_return std::unexpected(
        session_error(500, "internal", "session has no instance_id", "服务出现问题，请稍后再试"));
  }
  const core::Uuid instance_id = *session.instance_id;
  co_return SendSession{.session = std::move(session), .instance_id = instance_id};
}

} // namespace

asio::awaitable<std::expected<SendSession, AppError>>
resolve_text_session(AppState state, core::Uuid session_id, core::Uuid user_id) {
  co_return co_await resolve_session(std::move(state), session_id, user_id, false);
}

asio::awaitable<std::expected<SendSession, AppError>>
resolve_send_session(AppState state, core::Uuid session_id, core::Uuid user_id) {
  co_return co_await resolve_session(std::move(state), session_id, user_id, true);
}

} // namespace eros::server::routes
