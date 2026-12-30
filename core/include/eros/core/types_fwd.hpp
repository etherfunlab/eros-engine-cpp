// SPDX-License-Identifier: MIT
#pragma once

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace eros::core {

namespace json {
class JsonReader;
} // namespace json

// A caller-supplied system-prompt fragment. The engine treats `text` as opaque and inserts it
// verbatim; `tag` is for logging and observability only.
struct PromptTrait {
  std::string tag;
  std::string text;

  bool operator==(const PromptTrait&) const = default;
};

void to_json(Json& j, const PromptTrait& value);
void from_json(const Json& j, PromptTrait& value);

// Caller-supplied passthrough for per-request audit and analytics. The engine never inspects
// these fields.
struct LlmAudit {
  std::optional<std::string> user;
  std::optional<std::string> session_id;
  std::optional<std::map<std::string, Value>> metadata;

  bool operator==(const LlmAudit&) const = default;
};

void to_json(Json& j, const LlmAudit& value);
void from_json(const Json& j, LlmAudit& value);

// A message the caller quoted via `reply_to_message_id`, resolved to its text.
struct QuotedMessage {
  Uuid message_id;
  // `chat_messages.role` of the quoted row: decides whether the prompt attributes the line to the
  // user or to the persona.
  std::string role;
  std::string content;
  // When the quoted line was sent.
  Timestamp sent_at;
  // The user line the quoted message answered, when the quote should carry the exchange that
  // produced it.
  std::optional<std::string> trigger;

  bool operator==(const QuotedMessage&) const = default;
};

void to_json(Json& j, const QuotedMessage& value);
void from_json(const Json& j, QuotedMessage& value);

// Who leads in a passion act; the other side is passive.
enum class Party : std::uint8_t { User, Persona };

void to_json(Json& j, Party value);
void from_json(const Json& j, Party& value);

// What one side of a passion act wears.
struct SideClothing {
  struct FullNaked {
    bool operator==(const FullNaked&) const = default;
  };
  struct HalfNaked {
    bool operator==(const HalfNaked&) const = default;
  };
  struct Custom {
    std::string _0;

    bool operator==(const Custom&) const = default;
  };

  std::variant<FullNaked, HalfNaked, Custom> value;

  bool operator==(const SideClothing&) const = default;
};

// Externally tagged: `"full_naked"`, `"half_naked"` or `{"custom": "..."}`.
void to_json(Json& j, const SideClothing& value);
void from_json(const Json& j, SideClothing& value);

// What both sides of a passion act wear: `false` both fully naked, `true` both as they are, or one
// value per side, a missing side fully naked.
struct RemainClothing {
  struct Flag {
    bool _0;

    bool operator==(const Flag&) const = default;
  };
  struct Sides {
    std::optional<SideClothing> active;
    std::optional<SideClothing> passive;

    bool operator==(const Sides&) const = default;
  };

  std::variant<Flag, Sides> value{Flag{false}};

  bool operator==(const RemainClothing&) const = default;
};

bool is_default(const RemainClothing& self);

// Untagged: a boolean, or an object of the two sides.
void to_json(Json& j, const RemainClothing& value);
void from_json(const Json& j, RemainClothing& value);

// How long a date the user proposes lasts.
enum class DateDuration : std::uint8_t { Short, Mid };

std::int64_t hours(DateDuration self);
std::string_view as_str(DateDuration self);
std::optional<DateDuration> DateDuration_parse(std::string_view s);

void to_json(Json& j, DateDuration value);
void from_json(const Json& j, DateDuration& value);

// Which dance a dance action names. Wording only: no rule reads it. `Custom` is a dance in the
// user's own words, carried in the action's `name`. Stored in the user row's `metadata.action`,
// so the wire names are a persisted contract.
enum class DanceStyle : std::uint8_t {
  Ballroom,
  Courtly,
  Sexy,
  Tiktok,
  House,
  Hiphop,
  Flamenco,
  Oriental,
  Indian,
  Arabic,
  Ballet,
  Jazz,
  Latin,
  Tango,
  Cossack,
  Austronesian,
  Indigenous,
  African,
  Kpop,
  Pole,
  Folk,
  Contemporary,
  Geisha,
  Disco,
  Street,
  Breaking,
  Popping,
  Locking,
  Waacking,
  Voguing,
  Krump,
  Shuffle,
  Hula,
  Turkish,
  Taike,
  Belly,
  Custom,
};

// Every style, `Custom` last.
inline constexpr std::array<DanceStyle, 37> DanceStyle_ALL{
    DanceStyle::Ballroom,     DanceStyle::Courtly,    DanceStyle::Sexy,
    DanceStyle::Tiktok,       DanceStyle::House,      DanceStyle::Hiphop,
    DanceStyle::Flamenco,     DanceStyle::Oriental,   DanceStyle::Indian,
    DanceStyle::Arabic,       DanceStyle::Ballet,     DanceStyle::Jazz,
    DanceStyle::Latin,        DanceStyle::Tango,      DanceStyle::Cossack,
    DanceStyle::Austronesian, DanceStyle::Indigenous, DanceStyle::African,
    DanceStyle::Kpop,         DanceStyle::Pole,       DanceStyle::Folk,
    DanceStyle::Contemporary, DanceStyle::Geisha,     DanceStyle::Disco,
    DanceStyle::Street,       DanceStyle::Breaking,   DanceStyle::Popping,
    DanceStyle::Locking,      DanceStyle::Waacking,   DanceStyle::Voguing,
    DanceStyle::Krump,        DanceStyle::Shuffle,    DanceStyle::Hula,
    DanceStyle::Turkish,      DanceStyle::Taike,      DanceStyle::Belly,
    DanceStyle::Custom,
};

// The stored and wire value.
std::string_view as_str(DanceStyle self);
std::optional<DanceStyle> DanceStyle_parse(std::string_view s);
// What the prompts call the dance; nullopt for `Custom`, which is called by its name.
std::optional<std::string_view> zh(DanceStyle self);

void to_json(Json& j, DanceStyle value);
void from_json(const Json& j, DanceStyle& value);

// The words that stand for 舞 in a dance's phrase: the style's own, or the user's `name` quoted
// with 「」 so that it reads as data. A `Custom` without a name reads as a plain dance.
std::string dance_words(DanceStyle style, std::optional<std::string_view> name);

// Which outfit an `ask_wear` names. `Custom` is an outfit in the user's own words, carried in the
// action's `name`. Stored in the user row's `metadata.action`, so the wire names are a persisted
// contract.
enum class WearStyle : std::uint8_t {
  Home,
  Casual,
  Sportswear,
  WorkUniform,
  Underwear,
  Lingerie,
  Swimsuit,
  Formal,
  Gown,
  Military,
  Favorite,
  Folk,
  Summer,
  Winter,
  Maid,
  Kimono,
  Qipao,
  Hawaiian,
  Towel,
  Bathrobe,
  Topless,
  Pajamas,
  SexyPajamas,
  Hanfu,
  CourtDress,
  Yuppie,
  Gentleman,
  JkUniform,
  Jersey,
  Yukata,
  Leaves,
  Leaf,
  Ninja,
  Samurai,
  Nurse,
  Nun,
  Monk,
  NakedApron,
  Custom,
};

// Every style, `Custom` last.
inline constexpr std::array<WearStyle, 39> WearStyle_ALL{
    WearStyle::Home,       WearStyle::Casual,     WearStyle::Sportswear,  WearStyle::WorkUniform,
    WearStyle::Underwear,  WearStyle::Lingerie,   WearStyle::Swimsuit,    WearStyle::Formal,
    WearStyle::Gown,       WearStyle::Military,   WearStyle::Favorite,    WearStyle::Folk,
    WearStyle::Summer,     WearStyle::Winter,     WearStyle::Maid,        WearStyle::Kimono,
    WearStyle::Qipao,      WearStyle::Hawaiian,   WearStyle::Towel,       WearStyle::Bathrobe,
    WearStyle::Topless,    WearStyle::Pajamas,    WearStyle::SexyPajamas, WearStyle::Hanfu,
    WearStyle::CourtDress, WearStyle::Yuppie,     WearStyle::Gentleman,   WearStyle::JkUniform,
    WearStyle::Jersey,     WearStyle::Yukata,     WearStyle::Leaves,      WearStyle::Leaf,
    WearStyle::Ninja,      WearStyle::Samurai,    WearStyle::Nurse,       WearStyle::Nun,
    WearStyle::Monk,       WearStyle::NakedApron, WearStyle::Custom,
};

// The stored and wire value.
std::string_view as_str(WearStyle self);
std::optional<WearStyle> WearStyle_parse(std::string_view s);
// What the prompts call the outfit; nullopt for `Custom`, which is called by its name.
std::optional<std::string_view> zh(WearStyle self);

void to_json(Json& j, WearStyle value);
void from_json(const Json& j, WearStyle& value);

// The words of the outfit an `ask_wear` names: the style's own, or the user's `name` quoted with
// 「」 so that it reads as data. A `Custom` without a name names no outfit.
std::optional<std::string> wear_words(WearStyle style, std::optional<std::string_view> name);

// What an `ask_wear_accessory` asks her to put on. Stored in the user row's `metadata.action`, so
// the wire names are a persisted contract.
enum class Accessory : std::uint8_t {
  Mask,
  Necklace,
  Earrings,
  Lipstick,
  Shoes,
  Socks,
  Stockings,
  Hat,
  TattooSticker,
};

inline constexpr std::array<Accessory, 9> Accessory_ALL{
    Accessory::Mask,      Accessory::Necklace, Accessory::Earrings,
    Accessory::Lipstick,  Accessory::Shoes,    Accessory::Socks,
    Accessory::Stockings, Accessory::Hat,      Accessory::TattooSticker,
};

// The stored and wire value.
std::string_view as_str(Accessory self);
std::optional<Accessory> Accessory_parse(std::string_view s);
// What the prompts call it.
std::string_view zh(Accessory self);
// The phrase her clothing line ends with once she has it on.
std::string_view worn(Accessory self);
// The verb of putting it on.
std::string_view verb(Accessory self);
// What a refusal of it is called.
std::string_view refusal(Accessory self);

void to_json(Json& j, Accessory value);
void from_json(const Json& j, Accessory& value);

// What a `give` action hands over. Consumables linger on the persona; valuables do not. The
// category is fixed; the optional `name` on the action is free text.
enum class GivenItem : std::uint8_t {
  Cigarette,
  Alcohol,
  Medicine,
  Food,
  SoftDrink,
  Tea,
  Coffee,
  Herb,
  Cuisine,
  Dessert,
  Soup,
  IceTreat,
  MilkTea,
  Watch,
  Gem,
  Gold,
  Camera,
  Cash,
  Antique,
  Artwork,
  Handmade,
  CreditCard,
  Flower,
  Jewelry,
  Car,
  Motorcycle,
  Boat,
  Horse,
  Bicycle,
  SportsCar,
  OffRoadVehicle,
  Truck,
  Necklace,
  Handbag,
  Book,
  Knife,
  Gun,
  Instrument,
  Cassette,
  Cd,
  Vinyl,
  Shoes,
};

void to_json(Json& j, GivenItem value);
void from_json(const Json& j, GivenItem& value);

// Which of the persona's lists an item belongs to: `item` for what she owns, `clothing` for her
// wardrobe.
enum class ItemKind : std::uint8_t { Item, Clothing };

std::string_view as_str(ItemKind self);
std::optional<ItemKind> ItemKind_parse(std::string_view s);

void to_json(Json& j, ItemKind value);
void from_json(const Json& j, ItemKind& value);

// What a user's turn does to the persona besides talking. Stored verbatim as the user row's
// `metadata.action`, so the JSON shape is a persisted contract: internally tagged with `type`, the
// wire name being the variant's name in snake case.
struct UserAction {
  // A variant without fields.
  struct Unit {
    bool operator==(const Unit&) const = default;
  };
  struct Give {
    GivenItem item;
    std::optional<std::string> name;
    std::uint8_t quantity;

    bool operator==(const Give&) const = default;
  };
  struct Kiss : Unit {};
  struct Hug : Unit {};
  struct Touch : Unit {};
  struct Lick : Unit {};
  struct FrenchKiss : Unit {};
  struct HugFromBehind : Unit {};
  struct Tease : Unit {};
  struct Pat : Unit {};
  struct Wink : Unit {};
  struct Blink : Unit {};
  struct AskMassage : Unit {};
  struct AskDancing {
    std::optional<DanceStyle> style;
    std::optional<std::string> name;

    bool operator==(const AskDancing&) const = default;
  };
  struct Photo : Unit {};
  struct Bluff : Unit {};
  struct Threaten : Unit {};
  struct Trick : Unit {};
  struct Strip : Unit {};
  struct AskStrip : Unit {};
  struct AskWear {
    std::optional<WearStyle> style;
    std::optional<std::string> name;

    bool operator==(const AskWear&) const = default;
  };
  struct AskWearAccessory {
    Accessory accessory;

    bool operator==(const AskWearAccessory&) const = default;
  };
  struct ShowerTogether : Unit {};
  struct BathTogether : Unit {};
  struct SaunaTogether : Unit {};
  struct ToiletTogether : Unit {};
  struct SmokeTogether : Unit {};
  struct FallAsleepTogether : Unit {};
  struct SexTogether {
    std::optional<std::string> name;
    std::optional<Party> active;
    RemainClothing remain_clothing;
    bool ignore_orientation = false;
    bool protection = true;

    bool operator==(const SexTogether&) const = default;
  };
  struct WalkTogether : Unit {};
  struct SmokeWeedTogether : Unit {};
  struct JogTogether : Unit {};
  struct YogaTogether : Unit {};
  struct StargazeTogether : Unit {};
  struct RideHorseTogether : Unit {};
  struct StreakTogether : Unit {};
  struct DrinkTogether : Unit {};
  struct Propose : Unit {};
  struct BreakUp : Unit {};
  struct HotSpringTogether : Unit {};
  struct FightTogether : Unit {};
  struct WorkoutTogether : Unit {};
  struct SwimTogether : Unit {};
  struct ScubaDiveTogether : Unit {};
  struct SurfTogether : Unit {};
  struct WindsurfTogether : Unit {};
  struct CycleTogether : Unit {};
  struct HikeTogether : Unit {};
  struct SkiTogether : Unit {};
  struct DanceTogether {
    std::optional<DanceStyle> style;
    std::optional<std::string> name;

    bool operator==(const DanceTogether&) const = default;
  };
  struct AdventureTogether : Unit {};
  struct PlayWithFireTogether : Unit {};
  struct SingTogether : Unit {};
  struct SkinnyDipTogether : Unit {};
  struct FreeDiveTogether : Unit {};
  struct SurfNakedTogether : Unit {};
  struct CommitCrimeTogether : Unit {};
  struct FishTogether : Unit {};
  struct RideHorseNakedTogether : Unit {};
  struct YogaNakedTogether : Unit {};
  struct HikeNakedTogether : Unit {};
  struct SkiNakedTogether : Unit {};
  struct HotSpringNakedTogether : Unit {};
  struct DanceNakedTogether {
    std::optional<DanceStyle> style;
    std::optional<std::string> name;

    bool operator==(const DanceNakedTogether&) const = default;
  };
  struct MassageTogether : Unit {};
  struct MassageNakedTogether : Unit {};
  struct DiscoTogether : Unit {};
  struct RockClimbTogether : Unit {};
  struct MushroomTogether : Unit {};
  struct SunbatheTogether : Unit {};
  struct ViewHouseTogether : Unit {};
  struct HotpotTogether : Unit {};
  struct HighSpeedRailTogether : Unit {};
  struct TreatMeal : Unit {};
  struct TreatMilkTea : Unit {};
  struct AskTreatMeal : Unit {};
  struct AskTreatMilkTea : Unit {};
  struct CookTogether : Unit {};
  struct SparTogether : Unit {};
  struct QuarrelTogether : Unit {};
  struct BuyCarTogether : Unit {};
  struct CampTogether : Unit {};
  struct BbqTogether : Unit {};
  struct HuntTogether : Unit {};
  struct FarmTogether : Unit {};
  struct CatchFishTogether : Unit {};
  struct CatchFishNakedTogether : Unit {};
  struct SeafoodTogether : Unit {};
  struct CustomTogether {
    std::string text;

    bool operator==(const CustomTogether&) const = default;
  };
  struct Challenge : Unit {};
  struct Bet : Unit {};
  struct PlayMahjong : Unit {};
  struct PlayPoker : Unit {};
  struct ChallengeCooking : Unit {};
  struct Custom {
    std::string text;

    bool operator==(const Custom&) const = default;
  };
  struct Tip {
    double amount_usd;

    bool operator==(const Tip&) const = default;
  };
  struct Gift {
    ItemKind kind;
    std::string name;

    bool operator==(const Gift&) const = default;
  };
  struct Date {
    DateDuration duration;
    std::string place;
    std::string content;

    bool operator==(const Date&) const = default;
  };

  std::variant<
      Give, Kiss, Hug, Touch, Lick, FrenchKiss, HugFromBehind, Tease, Pat, Wink, Blink, AskMassage,
      AskDancing, Photo, Bluff, Threaten, Trick, Strip, AskStrip, AskWear, AskWearAccessory,
      ShowerTogether, BathTogether, SaunaTogether, ToiletTogether, SmokeTogether,
      FallAsleepTogether, SexTogether, WalkTogether, SmokeWeedTogether, JogTogether, YogaTogether,
      StargazeTogether, RideHorseTogether, StreakTogether, DrinkTogether, Propose, BreakUp,
      HotSpringTogether, FightTogether, WorkoutTogether, SwimTogether, ScubaDiveTogether,
      SurfTogether, WindsurfTogether, CycleTogether, HikeTogether, SkiTogether, DanceTogether,
      AdventureTogether, PlayWithFireTogether, SingTogether, SkinnyDipTogether, FreeDiveTogether,
      SurfNakedTogether, CommitCrimeTogether, FishTogether, RideHorseNakedTogether,
      YogaNakedTogether, HikeNakedTogether, SkiNakedTogether, HotSpringNakedTogether,
      DanceNakedTogether, MassageTogether, MassageNakedTogether, DiscoTogether, RockClimbTogether,
      MushroomTogether, SunbatheTogether, ViewHouseTogether, HotpotTogether, HighSpeedRailTogether,
      TreatMeal, TreatMilkTea, AskTreatMeal, AskTreatMilkTea, CookTogether, SparTogether,
      QuarrelTogether, BuyCarTogether, CampTogether, BbqTogether, HuntTogether, FarmTogether,
      CatchFishTogether, CatchFishNakedTogether, SeafoodTogether, CustomTogether, Challenge, Bet,
      PlayMahjong, PlayPoker, ChallengeCooking, Custom, Tip, Gift, Date>
      value;

  bool operator==(const UserAction&) const = default;

  // The plain `sex_together`: no act, no leader, both fully naked, gated.
  static UserAction sex_together();
  // The `ask_wear` without a style.
  static UserAction ask_wear();
  // The three dance actions without a style: what each was before a style could be named.
  static UserAction ask_dancing();
  static UserAction dance_together();
  static UserAction dance_naked_together();
};

// A stored `ask_for_dance` reads as `dance_together`; a `fkk` key beside the fields is ignored.
void to_json(Json& j, const UserAction& value);
void from_json(const Json& j, UserAction& value);

// Whether this gesture carries the passion attribute.
bool is_passion(const UserAction& self);
// The user's own words of a `custom_together`, a `sex_together`'s act name, or the words of a
// dance together that names its style: what the event it places is about. nullopt for every other
// action.
std::optional<std::string> together_text(const UserAction& self);
// The words of the dance a dance action names; nullopt for a dance action without a style and for
// every other action.
std::optional<std::string> dance_words(const UserAction& self);
// The style and the name of an `ask_wear`; nullopt for every other action. The name views the
// action's own text, so a temporary action is refused.
std::optional<std::pair<std::optional<WearStyle>, std::optional<std::string_view>>>
wear(const UserAction& self);
std::optional<std::pair<std::optional<WearStyle>, std::optional<std::string_view>>>
wear(const UserAction&&) = delete;
// The accessory of an `ask_wear_accessory`; nullopt for every other action.
std::optional<Accessory> accessory(const UserAction& self);
// What this action has her take, and how many: a `give` its item and quantity, a habit action one
// cigarette, herb or drink, a hot pot, a meal or cooking together one dish and a milk tea one milk
// tea. nullopt for every other action.
std::optional<std::pair<GivenItem, std::uint8_t>> consumed(const UserAction& self);

// The action as the user row's `metadata.action` stores it: its own JSON, with `"fkk": true` beside
// the fields when the user set `fkk`. The key is never written false.
Value stored_action(const UserAction& action, bool fkk);
// Whether a stored `metadata.action` carries `fkk: true`.
bool stored_fkk(const Value& raw);

// Whether the persona accepts a user action. Decided by the PDE judge before the reply; accept
// whenever the judge did not decide.
enum class ActionResponse : std::uint8_t { Accept, Refuse };

std::string_view as_str(ActionResponse self);

void to_json(Json& j, ActionResponse value);
void from_json(const Json& j, ActionResponse& value);
// `ActionResponse` as serde's derived `Deserialize` reads it from JSON text.
ActionResponse read_action_response(json::JsonReader& reader);

// Which reference image an image turn should build on. `Face` is the static avatar or face
// reference, `Previous` the previously generated image. Defaults to `Face`.
enum class ImageRef : std::uint8_t { Face, Previous };

void to_json(Json& j, ImageRef value);
void from_json(const Json& j, ImageRef& value);
// `ImageRef` as serde's derived `Deserialize` reads it from JSON text.
ImageRef read_image_ref(json::JsonReader& reader);

// Action decision produced by the PDE. Not serialised to any DB or SSE wire path.
enum class ActionType : std::uint8_t {
  ReplyText,
  Ghost,
  ReplyImage,     // reserved: degrades to ReplyText until the image executor ships
  ReplyTextImage, // reserved: degrades to ReplyText until the image executor ships
  ProductQa,
  Proactive,
};

// True for actions that produce a text reply downstream.
bool is_text_reply(ActionType self);
// True for actions that promise a photo this turn.
bool promises_image(ActionType self);
// True for actions whose turn carries a text reply the persona speaks.
bool bears_text(ActionType self);

// Tone directive for the reply generation. Its wire names are the variant names as written.
enum class ReplyStyle : std::uint8_t { Warm, Neutral, Cold, Tsundere, Excited };

void to_json(Json& j, ReplyStyle value);
void from_json(const Json& j, ReplyStyle& value);

// How this turn's reply relates to the user's message: the judge's call.
enum class ReplyMode : std::uint8_t { Listen, Follow, Ask, Judge };

std::string_view as_str(ReplyMode self);

void to_json(Json& j, ReplyMode value);
void from_json(const Json& j, ReplyMode& value);
// `ReplyMode` as serde's derived `Deserialize` reads it from JSON text.
ReplyMode read_reply_mode(json::JsonReader& reader);

// Engine-rolled per-turn nudges, rendered as the prompt's `[this_turn]` block (all false: block
// omitted).
struct TurnNudges {
  bool affirm = false;
  bool share_slice = false;
  bool open_question = false;

  bool operator==(const TurnNudges&) const = default;
};

void to_json(Json& j, const TurnNudges& value);

// Conversation signals computed from chat history.
struct ConversationSignals {
  std::int64_t message_count = 0;
  double hours_since_last_message = 0.0;
  std::int32_t ghost_streak = 0;
  std::optional<double> hours_since_last_ghost;
};

// Response from the chat engine: the text reply plus opaque OpenRouter wire echoes. The three echo
// fields are empty when no LLM call was made or when upstream omitted them.
struct ChatResponse {
  std::string reply;
  std::optional<std::string> generation_id;
  std::optional<std::string> model;
  std::optional<Value> usage;
};

} // namespace eros::core
