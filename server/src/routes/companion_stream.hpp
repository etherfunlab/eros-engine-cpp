// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/companion_stream.rs`, the request side of
// `POST /comp/chat/{session_id}/message/stream`: the request body, its validation, and the
// session it is sent to.

#include "app_state.hpp"
#include "byok.hpp"
#include "error.hpp"
#include "routes/companion.hpp"
#include "routes/user_gender.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::routes {

inline constexpr std::size_t MAX_CONTENT_CHARS = 4096;
inline constexpr std::size_t MAX_TIER_LEN = 32;
inline constexpr std::size_t MAX_IMAGE_URL_LEN = 2048;
inline constexpr double MAX_TIP_USD = 1'000'000'000.0;
inline constexpr std::size_t MAX_ACTION_NAME_CHARS = 32;
inline constexpr std::size_t MAX_ACTION_TEXT_CHARS = 100;
inline constexpr std::size_t MAX_DATE_PLACE_CHARS = 40;
inline constexpr std::size_t MAX_DATE_CONTENT_CHARS = 120;
inline constexpr std::uint32_t MAX_ACTION_QUANTITY = 99;
// An item name or an outfit.
inline constexpr std::size_t MAX_ITEM_NAME_CHARS = 64;
inline constexpr std::size_t MIN_CLIENT_MSG_ID_LEN = 26;
inline constexpr std::size_t MAX_CLIENT_MSG_ID_LEN = 36;
inline constexpr std::uint32_t CONCURRENT_STREAMS_PER_USER = 3;

// `item_name`: an item name or an outfit, trimmed, 1..=64 characters, no line-break or control
// character. The error is the 422's reason, naming `field`.
std::expected<std::string, std::string> item_name(std::string_view raw, std::string_view field);

// `validated_outfit`: the request's `outfit` as an item name; blank reads as absent.
std::expected<std::optional<std::string>, std::string>
validated_outfit(const std::optional<std::string>& raw);

// `AffinityScopeName`.
enum class AffinityScopeName : std::uint8_t { Full, BondAndChemistry, Bond, Chemistry, None };

// `AffinityScopeDto` (untagged): a named scope or a list of axes.
struct AffinityScopeDto {
  std::variant<AffinityScopeName, std::vector<core::AffinityAxis>> value;

  [[nodiscard]] core::AffinityScope resolve() const;

  bool operator==(const AffinityScopeDto&) const = default;
};

AffinityScopeDto read_affinity_scope(core::json::JsonReader& reader);
core::Value to_value(const AffinityScopeDto& dto);

// `ImageReplyParams`.
struct ImageReplyParams {
  bool force = false;
  std::optional<llm::model_config::StyleKey> style;
  std::optional<std::string> aspect_ratio;
  std::optional<std::string> prompt_variant;

  bool operator==(const ImageReplyParams&) const = default;
};

ImageReplyParams read_image_params(core::json::JsonReader& reader);
core::Value to_value(const ImageReplyParams& params);

// `Option<StyleKey>`.
std::optional<llm::model_config::StyleKey> read_optional_style(core::json::JsonReader& reader);

// `UserActionKind`: which action a turn carries. Its enumerators are in the order of
// `core::UserAction`'s alternatives, so a kind is the index of the action it names.
enum class UserActionKind : std::uint8_t {
  Give,
  Kiss,
  Hug,
  Touch,
  Lick,
  FrenchKiss,
  HugFromBehind,
  Tease,
  Pat,
  Wink,
  Blink,
  AskMassage,
  AskDancing,
  Photo,
  Bluff,
  Threaten,
  Trick,
  Strip,
  AskStrip,
  AskWear,
  AskWearAccessory,
  ShowerTogether,
  BathTogether,
  SaunaTogether,
  ToiletTogether,
  SmokeTogether,
  FallAsleepTogether,
  SexTogether,
  WalkTogether,
  SmokeWeedTogether,
  JogTogether,
  YogaTogether,
  StargazeTogether,
  RideHorseTogether,
  StreakTogether,
  DrinkTogether,
  Propose,
  BreakUp,
  HotSpringTogether,
  FightTogether,
  WorkoutTogether,
  SwimTogether,
  ScubaDiveTogether,
  SurfTogether,
  WindsurfTogether,
  CycleTogether,
  HikeTogether,
  SkiTogether,
  DanceTogether,
  AdventureTogether,
  PlayWithFireTogether,
  SingTogether,
  SkinnyDipTogether,
  FreeDiveTogether,
  SurfNakedTogether,
  CommitCrimeTogether,
  FishTogether,
  RideHorseNakedTogether,
  YogaNakedTogether,
  HikeNakedTogether,
  SkiNakedTogether,
  HotSpringNakedTogether,
  DanceNakedTogether,
  MassageTogether,
  MassageNakedTogether,
  DiscoTogether,
  RockClimbTogether,
  MushroomTogether,
  SunbatheTogether,
  ViewHouseTogether,
  HotpotTogether,
  HighSpeedRailTogether,
  TreatMeal,
  TreatMilkTea,
  AskTreatMeal,
  AskTreatMilkTea,
  CookTogether,
  SparTogether,
  QuarrelTogether,
  BuyCarTogether,
  CampTogether,
  BbqTogether,
  HuntTogether,
  FarmTogether,
  CatchFishTogether,
  CatchFishNakedTogether,
  SeafoodTogether,
  CustomTogether,
  Challenge,
  Bet,
  PlayMahjong,
  PlayPoker,
  ChallengeCooking,
  Custom,
  Tip,
  Gift,
  Date,
};

// Upstream's DTO enums whose variants are the core enums' own, in the same order.
using GivenItemDto = core::GivenItem;
using ItemKindDto = core::ItemKind;
using PartyDto = core::Party;
using DateDurationDto = core::DateDuration;
using AccessoryDto = core::Accessory;

// `SideClothingDto`: `full_naked`, `half_naked`, `{"custom": text}` or `{"custom_base64": text}`.
struct SideClothingDto {
  enum class Kind : std::uint8_t { FullNaked, HalfNaked, Custom, CustomBase64 };
  Kind kind = Kind::FullNaked;
  // The text of `Custom` and `CustomBase64`.
  std::string text;

  bool operator==(const SideClothingDto&) const = default;
};

// `ClothingSidesDto` (`deny_unknown_fields`).
struct ClothingSidesDto {
  std::optional<SideClothingDto> active;
  std::optional<SideClothingDto> passive;

  bool operator==(const ClothingSidesDto&) const = default;
};

// `RemainClothingDto` (untagged): a flag, or what each side wears.
struct RemainClothingDto {
  std::variant<bool, ClothingSidesDto> value;

  bool operator==(const RemainClothingDto&) const = default;
};

// `UserActionDto`: an action the user does this turn besides talking.
struct UserActionDto {
  UserActionKind kind = UserActionKind::Give;
  std::optional<GivenItemDto> item;
  // Wire name `kind`.
  std::optional<ItemKindDto> item_kind;
  std::optional<std::string> name;
  std::optional<std::string> style;
  std::optional<std::string> name_base64;
  std::optional<PartyDto> active;
  std::optional<RemainClothingDto> remain_clothing;
  std::optional<bool> ignore_orientation;
  std::optional<bool> protection;
  std::optional<std::uint32_t> quantity;
  std::optional<std::string> text;
  std::optional<double> amount_usd;
  std::optional<DateDurationDto> duration;
  std::optional<std::string> place;
  std::optional<std::string> content;
  std::optional<bool> fkk;
  std::optional<AccessoryDto> accessory;

  // Whether the user set `fkk` on this action.
  [[nodiscard]] bool fkk_set() const { return fkk == true; }

  // `to_core`: the engine's action. The error is the 422's reason.
  [[nodiscard]] std::expected<core::UserAction, std::string> to_core() const;

  bool operator==(const UserActionDto&) const = default;
};

UserActionDto read_user_action(core::json::JsonReader& reader);

// The fields `Serialize` writes, in declaration order: `type`, then each that is set.
std::vector<std::pair<std::string_view, core::Value>> wire_fields(const UserActionDto& dto);

core::Value to_value(const UserActionDto& dto);

// `UserGender::read`: `"male"` or `"female"` exactly; anything else, a non-string included, is
// none.
std::optional<UserGender> read_user_gender(const std::optional<core::Value>& raw);

// The word the image composer's `[对方]` section carries.
std::string_view zh(UserGender gender);

core::Value to_value(UserGender gender);

// `Option<MemoryScope>`.
std::optional<core::MemoryScope> read_optional_memory_scope(core::json::JsonReader& reader);

// `StreamSendRequest`. Unknown fields are ignored, as upstream does not deny them.
struct StreamSendRequest {
  std::string content;
  std::string client_msg_id;
  std::optional<std::vector<PromptTraitDto>> prompt_traits;
  std::optional<LlmAuditDto> audit;
  std::optional<std::string> tier;
  std::optional<core::MemoryScope> memory_scope;
  std::optional<AffinityScopeDto> affinity_scope;
  std::optional<std::string> image_url;
  std::optional<ImageReplyParams> image;
  std::optional<core::Uuid> reply_to_message_id;
  std::optional<std::string> user_timezone;
  std::optional<std::string> user_country;
  std::optional<std::string> user_region;
  std::optional<core::Value> user_gender;
  std::optional<UserActionDto> action;
  std::optional<std::string> outfit;
  std::optional<byok::ByokRequest> byok;
  std::optional<std::string> character;

  bool operator==(const StreamSendRequest&) const = default;
};

StreamSendRequest read_stream_send_request(core::json::JsonReader& reader);

// `image_url_is_valid`: an absolute http(s) URL with a non-empty host, no white space anywhere,
// at most `MAX_IMAGE_URL_LEN` bytes.
bool image_url_is_valid(std::string_view url);

// `validate_payload`: the request's own checks, in upstream's order. Every refusal is a stream
// pre-error.
std::expected<void, AppError> validate_payload(const StreamSendRequest& req);

// `validate_send_basics`: the content cap, the `client_msg_id` shape and `tier`.
std::expected<void, AppError> validate_send_basics(std::string_view content,
                                                   std::string_view client_msg_id,
                                                   const std::optional<std::string>& tier);

// `validate_image_params`: a supported aspect ratio when one is given.
std::expected<void, AppError> validate_image_params(const std::optional<ImageReplyParams>& image);

// `validate_tier`: `[a-z0-9_]{1,32}` when given.
std::expected<void, AppError> validate_tier(const std::optional<std::string>& tier);

// `aspect_ratio_supported`.
bool aspect_ratio_supported(std::string_view ar);

// `validate_image_capability`: `image.force` needs `[tasks.chat_image_prompt_compose]`.
std::expected<void, AppError>
validate_image_capability(const StreamSendRequest& req,
                          const llm::model_config::ModelConfig& model_config);

// A session a send route may write to, and its instance.
struct SendSession {
  store::repo::chat::ChatSession session;
  core::Uuid instance_id;
};

// `resolve_text_session`: the session, owned by `user_id`, on the text channel, with an instance.
boost::asio::awaitable<std::expected<SendSession, AppError>>
resolve_text_session(AppState state, core::Uuid session_id, core::Uuid user_id);

// `resolve_send_session`: as `resolve_text_session`, a date's `activity` session admitted too.
boost::asio::awaitable<std::expected<SendSession, AppError>>
resolve_send_session(AppState state, core::Uuid session_id, core::Uuid user_id);

// `UserAction` of the request, none when it has none or one that does not convert.
std::optional<core::UserAction> action_of(const StreamSendRequest& req);

// `resolve_quote`: the message a send answers, as the model reads it; none when the session has no
// such message.
boost::asio::awaitable<std::expected<std::optional<core::QuotedMessage>, AppError>>
resolve_quote(store::Pool pool, core::Uuid session_id, std::optional<core::Uuid> reply_to);

// `build_user_row_metadata`: what the user row keeps of its request. The `_raw` keys are the
// request's own values, beside the resolved ones the assistant row records. None when there is
// nothing to keep.
std::optional<core::Value> build_user_row_metadata(const StreamSendRequest& req,
                                                   const std::optional<core::QuotedMessage>& quote);

// `companion_stream::router()`: `POST /comp/chat/{session_id}/message/stream` behind the
// authenticated tree's layers. A turn runs apart from the request that asked for it.
void companion_stream(http::Router& router, const AppState& state);

} // namespace eros::server::routes
