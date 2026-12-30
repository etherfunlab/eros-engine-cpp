// SPDX-License-Identifier: MIT
// The request side of `POST /comp/chat/{session_id}/message/stream`: the body decoded as serde
// decodes it, every validator's refusal with upstream's status and body, the session it resolves,
// the queue row's params, and the per-user stream slots. Expected decoding texts and params were
// produced by serde 1.0.229, serde_json 1.0.151, serde_path_to_error 0.1.20, uuid 1.26.1 and
// axum 0.8.9 over the same bodies.

#include "app_state.hpp"
#include "byoc.hpp"
#include "byok.hpp"
#include "config/env.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/rejection.hpp"
#include "http/response.hpp"
#include "prompt/holiday.hpp"
#include "routes/companion.hpp"
#include "routes/companion_async.hpp"
#include "routes/companion_stream.hpp"
#include "support/app_test.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/beast/http/message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace http = eros::server::http;
namespace routes = eros::server::routes;
namespace byok = eros::server::byok;
namespace byoc = eros::server::byoc;
using eros::core::Uuid;
using eros::core::Value;
using eros::server::AppError;
using eros::server::StreamPreError;
using eros::server::StreamSlots;
using eros::store::testing::id;
using routes::QueuedTurnParams;
using routes::StreamSendRequest;

std::string params_text(const StreamSendRequest& req) {
  return eros::core::json::value_text(routes::to_value(routes::queued_params(req)));
}

// The params as the worker reads them back.
std::expected<QueuedTurnParams, std::string> read_params(std::string_view text) {
  return eros::core::json::read_content(text, routes::read_queued_turn_params);
}

std::expected<StreamSendRequest, http::Rejection> decode(std::string_view body) {
  return http::decode_json(body, &routes::read_stream_send_request);
}

StreamSendRequest must_decode(std::string_view body) {
  auto req = decode(body);
  INFO(body);
  INFO((req ? std::string{} : req.error().body));
  REQUIRE(req.has_value());
  return std::move(*req);
}

// The process's `raw_value` key rule turned on, as `main` turns it on, for one test.
class RawValueKey {
public:
  RawValueKey() { eros::core::json::set_raw_value_key_default(true); }
  RawValueKey(const RawValueKey&) = delete;
  RawValueKey& operator=(const RawValueKey&) = delete;
  RawValueKey(RawValueKey&&) = delete;
  RawValueKey& operator=(RawValueKey&&) = delete;
  ~RawValueKey() { eros::core::json::set_raw_value_key_default(before_); }

private:
  bool before_ = eros::core::json::raw_value_key_default();
};

struct DecodeCase {
  std::string_view id;
  std::string_view body;
  // 0 when the body decodes; then `expected` is the params text.
  unsigned status;
  std::string_view expected;
};

// clang-format off
constexpr auto kDecodeCases = std::to_array<DecodeCase>({
    {.id = "full",
     .body = R"~({"content":"你好","client_msg_id":"01JABCDEFGHJKMNPQRSTVWXYZ0","prompt_traits":[{"tag":"tone","text":"Be brief."}],"audit":{"user":"u-hash","session_id":"conv-1","metadata":{"b":"2","a":"1"}},"tier":"premium","memory_scope":"neutral_only","affinity_scope":["trust","warmth"],"image_url":"https://example.com/a.png","image":{"force":false,"style":"anime","aspect_ratio":"3:4","prompt_variant":"0","mode":"x"},"reply_to_message_id":"67e55044-10b1-426f-9247-bb680e5fe0c8","user_timezone":"  Asia/Taipei  ","user_country":"TW","user_region":"TPE","user_gender":"female","action":{"type":"sex_together","name":"slow","active":"persona","remain_clothing":{"active":{"custom":"silk robe"},"passive":"half_naked"},"ignore_orientation":true,"protection":false,"fkk":true},"outfit":" summer dress ","byok":{"providers":{"mine":{"chat":"https://llm.example/v1/chat/completions","api_key":"k","headers":{"x-a":"1"}}},"model":{"m@mine":2.5},"fallback":["n@mine"],"retry_depth":1,"output_regex":[{"pattern":"x+","replacement":"","models":["m"]}],"fallback_to_platform":true},"character":"sealed"})~",
     .status = 0,
     .expected = R"~({"action":{"active":"persona","fkk":true,"ignore_orientation":true,"name":"slow","protection":false,"remain_clothing":{"active":{"custom":"silk robe"},"passive":"half_naked"},"type":"sex_together"},"affinity_scope":["trust","warmth"],"audit":{"metadata":{"a":"1","b":"2"},"session_id":"conv-1","user":"u-hash"},"byok":{"fallback_to_platform":true},"image":{"aspect_ratio":"3:4","force":false,"prompt_variant":"0","style":"anime"},"image_url":"https://example.com/a.png","memory_scope":"neutral_only","outfit":"summer dress","prompt_traits":[{"tag":"tone","text":"Be brief."}],"reply_to_message_id":"67e55044-10b1-426f-9247-bb680e5fe0c8","tier":"premium","user_country":"TW","user_gender":"female","user_region":"TPE","user_timezone":"Asia/Taipei"})~",
    },
    {.id = "every_action_field",
     .body = R"~({"content":"hi","client_msg_id":"01JABCDEFGHJKMNPQRSTVWXYZ0","action":{"type":"give","item":"cash","kind":"clothing","name":"n","style":"jazz","name_base64":"bg==","active":"user","remain_clothing":true,"ignore_orientation":false,"protection":true,"quantity":3,"text":"t","amount_usd":12.5,"duration":"mid","place":"p","content":"c","fkk":false,"accessory":"tattoo_sticker"},"affinity_scope":"bond_and_chemistry","memory_scope":{"full":null},"image":{},"byok":{"providers":{},"model":["a@b","c@b"],"fallback":"z@b"}})~",
     .status = 0,
     .expected = R"~({"action":{"accessory":"tattoo_sticker","active":"user","amount_usd":12.5,"content":"c","duration":"mid","fkk":false,"ignore_orientation":false,"item":"cash","kind":"clothing","name":"n","name_base64":"bg==","place":"p","protection":true,"quantity":3,"remain_clothing":true,"style":"jazz","text":"t","type":"give"},"affinity_scope":"bond_and_chemistry","audit":null,"byok":{"fallback_to_platform":false},"image":{"aspect_ratio":null,"force":false,"prompt_variant":null,"style":null},"image_url":null,"memory_scope":"full","prompt_traits":null,"reply_to_message_id":null,"tier":null,"user_country":null,"user_region":null,"user_timezone":null})~",
    },
    {.id = "minimal",
     .body = R"~({"content": "hi", "client_msg_id": "01JABCDEFGHJKMNPQRSTVWXYZ0"})~",
     .status = 0,
     .expected = R"~({"action":null,"affinity_scope":null,"audit":null,"image":null,"image_url":null,"memory_scope":null,"prompt_traits":null,"reply_to_message_id":null,"tier":null,"user_country":null,"user_region":null,"user_timezone":null})~",
    },
    {.id = "optional_nulls",
     .body = R"~({"content": "hi", "client_msg_id": "01JABCDEFGHJKMNPQRSTVWXYZ0", "prompt_traits": null, "audit": null, "tier": null, "memory_scope": null, "affinity_scope": null, "image_url": null, "image": null, "reply_to_message_id": null, "user_timezone": null, "user_country": null, "user_region": null, "user_gender": null, "action": null, "outfit": null, "byok": null, "character": null})~",
     .status = 0,
     .expected = R"~({"action":null,"affinity_scope":null,"audit":null,"image":null,"image_url":null,"memory_scope":null,"prompt_traits":null,"reply_to_message_id":null,"tier":null,"user_country":null,"user_region":null,"user_timezone":null})~",
    },
    {.id = "skipped_params",
     .body = R"~({"content": "hi", "client_msg_id": "01JABCDEFGHJKMNPQRSTVWXYZ0", "user_gender": 7, "outfit": "   ", "user_timezone": "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx", "user_country": " ", "user_region": "CA"})~",
     .status = 0,
     .expected = R"~({"action":null,"affinity_scope":null,"audit":null,"image":null,"image_url":null,"memory_scope":null,"prompt_traits":null,"reply_to_message_id":null,"tier":null,"user_country":null,"user_region":"CA","user_timezone":null})~",
    },
    {.id = "unknown_field",
     .body = R"~({"content":"hi","client_msg_id":"01JABCDEFGHJKMNPQRSTVWXYZ0","zzz":{"deep":[1,2]},"big":1e400})~",
     .status = 0,
     .expected = R"~({"action":null,"affinity_scope":null,"audit":null,"image":null,"image_url":null,"memory_scope":null,"prompt_traits":null,"reply_to_message_id":null,"tier":null,"user_country":null,"user_region":null,"user_timezone":null})~",
    },
    {.id = "wrong_type_content",
     .body = R"~({"content":5,"client_msg_id":"x"})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: content: invalid type: integer `5`, expected a string at line 1 column 12)~",
    },
    {.id = "two_faults",
     .body = R"~({"client_msg_id":"x","tier":7,"content":true})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: tier: invalid type: integer `7`, expected a string at line 1 column 29)~",
    },
    {.id = "two_faults_variant_then_syntax",
     .body = R"~({"memory_scope":"everything","content":"hi" "client_msg_id":"x"})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: memory_scope: unknown variant `everything`, expected one of `full`, `neutral_and_relationship`, `relationship_only`, `neutral_only`, `insights_only`, `none` at line 1 column 28)~",
    },
    {.id = "missing_client_msg_id",
     .body = R"~({"content":"hi"})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: missing field `client_msg_id` at line 1 column 16)~",
    },
    {.id = "missing_both",
     .body = R"~({})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: missing field `content` at line 1 column 2)~",
    },
    {.id = "duplicate_content",
     .body = R"~({"content":"a","client_msg_id":"x","content":"b"})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: duplicate field `content` at line 1 column 44)~",
    },
    {.id = "seq_ok",
     .body = R"~(["hi","01JABCDEFGHJKMNPQRSTVWXYZ0"])~",
     .status = 0,
     .expected = R"~({"action":null,"affinity_scope":null,"audit":null,"image":null,"image_url":null,"memory_scope":null,"prompt_traits":null,"reply_to_message_id":null,"tier":null,"user_country":null,"user_region":null,"user_timezone":null})~",
    },
    {.id = "seq_short",
     .body = R"~(["hi"])~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: invalid length 1, expected struct StreamSendRequest with 18 elements at line 1 column 6)~",
    },
    {.id = "seq_long",
     .body = R"~(["hi","x",null,null,null,null,null,null,null,null,null,null,null,null,null,null,null,null,"extra"])~",
     .status = 400,
     .expected = R"~(Failed to parse the request body as JSON: trailing characters at line 1 column 91)~",
    },
    {.id = "null_body",
     .body = R"~(null)~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: invalid type: null, expected struct StreamSendRequest at line 1 column 4)~",
    },
    {.id = "empty_body",
     .body = R"~()~",
     .status = 400,
     .expected = R"~(Failed to parse the request body as JSON: EOF while parsing a value at line 1 column 0)~",
    },
    {.id = "syntax",
     .body = R"~({"content":"hi",})~",
     .status = 400,
     .expected = R"~(Failed to parse the request body as JSON: trailing comma at line 1 column 17)~",
    },
    {.id = "trailing",
     .body = R"~({"content":"hi","client_msg_id":"x"} x)~",
     .status = 400,
     .expected = R"~(Failed to parse the request body as JSON: trailing characters at line 1 column 38)~",
    },
    {.id = "prompt_traits_bad",
     .body = R"~({"content":"hi","client_msg_id":"x","prompt_traits":[{"tag":"a","text":"b"},{"tag":1,"text":"b"}]})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: prompt_traits[1].tag: invalid type: integer `1`, expected a string at line 1 column 84)~",
    },
    {.id = "prompt_traits_missing_text",
     .body = R"~({"content":"hi","client_msg_id":"x","prompt_traits":[{"tag":"a"}]})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: prompt_traits[0]: missing field `text` at line 1 column 64)~",
    },
    {.id = "audit_metadata_any_value",
     .body = R"~({"content":"hi","client_msg_id":"x","audit":{"metadata":{"k":1,"k":[true]},"zz":1}})~",
     .status = 0,
     .expected = R"~({"action":null,"affinity_scope":null,"audit":{"metadata":{"k":[true]},"session_id":null,"user":null},"image":null,"image_url":null,"memory_scope":null,"prompt_traits":null,"reply_to_message_id":null,"tier":null,"user_country":null,"user_region":null,"user_timezone":null})~",
    },
    {.id = "audit_metadata_not_map",
     .body = R"~({"content":"hi","client_msg_id":"x","audit":{"metadata":[1]}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: audit.metadata: invalid type: sequence, expected a map at line 1 column 56)~",
    },
    {.id = "audit_user_type",
     .body = R"~({"content":"hi","client_msg_id":"x","audit":{"user":1}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: audit.user: invalid type: integer `1`, expected a string at line 1 column 53)~",
    },
    {.id = "memory_scope_unknown",
     .body = R"~({"content":"hi","client_msg_id":"x","memory_scope":"everything"})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: memory_scope: unknown variant `everything`, expected one of `full`, `neutral_and_relationship`, `relationship_only`, `neutral_only`, `insights_only`, `none` at line 1 column 63)~",
    },
    {.id = "memory_scope_type",
     .body = R"~({"content":"hi","client_msg_id":"x","memory_scope":3})~",
     .status = 400,
     .expected = R"~(Failed to parse the request body as JSON: memory_scope: expected value at line 1 column 52)~",
    },
    {.id = "affinity_scope_bad",
     .body = R"~({"content":"hi","client_msg_id":"x","affinity_scope":5})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: affinity_scope: data did not match any variant of untagged enum AffinityScopeDto at line 1 column 55)~",
    },
    {.id = "affinity_scope_axes_bad",
     .body = R"~({"content":"hi","client_msg_id":"x","affinity_scope":["warmth","nope"]})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: affinity_scope: data did not match any variant of untagged enum AffinityScopeDto at line 1 column 71)~",
    },
    {.id = "affinity_scope_named_map",
     .body = R"~({"content":"hi","client_msg_id":"x","affinity_scope":{"bond":null}})~",
     .status = 0,
     .expected = R"~({"action":null,"affinity_scope":"bond","audit":null,"image":null,"image_url":null,"memory_scope":null,"prompt_traits":null,"reply_to_message_id":null,"tier":null,"user_country":null,"user_region":null,"user_timezone":null})~",
    },
    {.id = "image_style_unknown",
     .body = R"~({"content":"hi","client_msg_id":"x","image":{"style":"oil"}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: image.style: unknown variant `oil`, expected one of `realistic`, `semi_realistic`, `anime` at line 1 column 58)~",
    },
    {.id = "image_force_type",
     .body = R"~({"content":"hi","client_msg_id":"x","image":{"force":"yes"}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: image.force: invalid type: string "yes", expected a boolean at line 1 column 58)~",
    },
    {.id = "image_seq",
     .body = R"~({"content":"hi","client_msg_id":"x","image":[true,"anime"]})~",
     .status = 0,
     .expected = R"~({"action":null,"affinity_scope":null,"audit":null,"image":{"aspect_ratio":null,"force":true,"prompt_variant":null,"style":"anime"},"image_url":null,"memory_scope":null,"prompt_traits":null,"reply_to_message_id":null,"tier":null,"user_country":null,"user_region":null,"user_timezone":null})~",
    },
    {.id = "reply_bad_uuid",
     .body = R"~({"content":"hi","client_msg_id":"x","reply_to_message_id":"not-a-uuid"})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: reply_to_message_id: UUID parsing failed: invalid character: found `n` at 0 at line 1 column 70)~",
    },
    {.id = "reply_uuid_int",
     .body = R"~({"content":"hi","client_msg_id":"x","reply_to_message_id":5})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: reply_to_message_id: invalid type: integer `5`, expected a formatted UUID string at line 1 column 59)~",
    },
    {.id = "user_gender_any",
     .body = R"~({"content":"hi","client_msg_id":"x","user_gender":{"x":[1]}})~",
     .status = 0,
     .expected = R"~({"action":null,"affinity_scope":null,"audit":null,"image":null,"image_url":null,"memory_scope":null,"prompt_traits":null,"reply_to_message_id":null,"tier":null,"user_country":null,"user_region":null,"user_timezone":null})~",
    },
    {.id = "raw_value_key",
     .body = R"~({"content":"hi","client_msg_id":"x","user_gender":{"$serde_json::private::RawValue":"\"male\""}})~",
     .status = 0,
     .expected = R"~({"action":null,"affinity_scope":null,"audit":null,"image":null,"image_url":null,"memory_scope":null,"prompt_traits":null,"reply_to_message_id":null,"tier":null,"user_country":null,"user_gender":"male","user_region":null,"user_timezone":null})~",
    },
    {.id = "action_missing_type",
     .body = R"~({"content":"hi","client_msg_id":"x","action":{"name":"x"}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: action: missing field `type` at line 1 column 57)~",
    },
    {.id = "action_type_unknown",
     .body = R"~({"content":"hi","client_msg_id":"x","action":{"type":"wave"}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: action.type: unknown variant `wave`, expected one of `give`, `kiss`, `hug`, `touch`, `lick`, `french_kiss`, `hug_from_behind`, `tease`, `pat`, `wink`, `blink`, `ask_massage`, `ask_dancing`, `photo`, `bluff`, `threaten`, `trick`, `strip`, `ask_strip`, `ask_wear`, `ask_wear_accessory`, `shower_together`, `bath_together`, `sauna_together`, `toilet_together`, `smoke_together`, `fall_asleep_together`, `sex_together`, `walk_together`, `smoke_weed_together`, `jog_together`, `yoga_together`, `stargaze_together`, `ride_horse_together`, `streak_together`, `drink_together`, `propose`, `break_up`, `hot_spring_together`, `fight_together`, `workout_together`, `swim_together`, `scuba_dive_together`, `surf_together`, `windsurf_together`, `cycle_together`, `hike_together`, `ski_together`, `dance_together`, `adventure_together`, `play_with_fire_together`, `sing_together`, `skinny_dip_together`, `free_dive_together`, `surf_naked_together`, `commit_crime_together`, `fish_together`, `ride_horse_naked_together`, `yoga_naked_together`, `hike_naked_together`, `ski_naked_together`, `hot_spring_naked_together`, `dance_naked_together`, `massage_together`, `massage_naked_together`, `disco_together`, `rock_climb_together`, `mushroom_together`, `sunbathe_together`, `view_house_together`, `hotpot_together`, `high_speed_rail_together`, `treat_meal`, `treat_milk_tea`, `ask_treat_meal`, `ask_treat_milk_tea`, `cook_together`, `spar_together`, `quarrel_together`, `buy_car_together`, `camp_together`, `bbq_together`, `hunt_together`, `farm_together`, `catch_fish_together`, `catch_fish_naked_together`, `seafood_together`, `custom_together`, `challenge`, `bet`, `play_mahjong`, `play_poker`, `challenge_cooking`, `custom`, `tip`, `gift`, `date` at line 1 column 59)~",
    },
    {.id = "action_item_unknown",
     .body = R"~({"content":"hi","client_msg_id":"x","action":{"type":"give","item":"rock"}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: action.item: unknown variant `rock`, expected one of `cigarette`, `alcohol`, `medicine`, `food`, `soft_drink`, `tea`, `coffee`, `herb`, `cuisine`, `dessert`, `soup`, `ice_treat`, `milk_tea`, `watch`, `gem`, `gold`, `camera`, `cash`, `antique`, `artwork`, `handmade`, `credit_card`, `flower`, `jewelry`, `car`, `motorcycle`, `boat`, `horse`, `bicycle`, `sports_car`, `off_road_vehicle`, `truck`, `necklace`, `handbag`, `book`, `knife`, `gun`, `instrument`, `cassette`, `cd`, `vinyl`, `shoes` at line 1 column 73)~",
    },
    {.id = "action_kind_unknown",
     .body = R"~({"content":"hi","client_msg_id":"x","action":{"type":"gift","kind":"pet"}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: action.kind: unknown variant `pet`, expected `item` or `clothing` at line 1 column 72)~",
    },
    {.id = "action_active_unknown",
     .body = R"~({"content":"hi","client_msg_id":"x","action":{"type":"sex_together","active":"both"}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: action.active: unknown variant `both`, expected `user` or `persona` at line 1 column 83)~",
    },
    {.id = "action_duration_unknown",
     .body = R"~({"content":"hi","client_msg_id":"x","action":{"type":"date","duration":"long"}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: action.duration: unknown variant `long`, expected `short` or `mid` at line 1 column 77)~",
    },
    {.id = "action_accessory_unknown",
     .body = R"~({"content":"hi","client_msg_id":"x","action":{"type":"ask_wear_accessory","accessory":"crown"}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: action.accessory: unknown variant `crown`, expected one of `mask`, `necklace`, `earrings`, `lipstick`, `shoes`, `socks`, `stockings`, `hat`, `tattoo_sticker` at line 1 column 93)~",
    },
    {.id = "action_quantity_negative",
     .body = R"~({"content":"hi","client_msg_id":"x","action":{"type":"give","quantity":-1}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: action.quantity: invalid value: integer `-1`, expected u32 at line 1 column 73)~",
    },
    {.id = "action_quantity_big",
     .body = R"~({"content":"hi","client_msg_id":"x","action":{"type":"give","quantity":4294967296}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: action.quantity: invalid value: integer `4294967296`, expected u32 at line 1 column 81)~",
    },
    {.id = "action_amount_string",
     .body = R"~({"content":"hi","client_msg_id":"x","action":{"type":"tip","amount_usd":"12"}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: action.amount_usd: invalid type: string "12", expected f64 at line 1 column 76)~",
    },
    {.id = "action_remain_bad",
     .body = R"~({"content":"hi","client_msg_id":"x","action":{"type":"sex_together","remain_clothing":"yes"}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: action.remain_clothing: data did not match any variant of untagged enum RemainClothingDto at line 1 column 92)~",
    },
    {.id = "action_remain_sides_unknown",
     .body = R"~({"content":"hi","client_msg_id":"x","action":{"type":"sex_together","remain_clothing":{"left":"full_naked"}}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: action.remain_clothing: data did not match any variant of untagged enum RemainClothingDto at line 1 column 108)~",
    },
    {.id = "action_remain_custom_unit",
     .body = R"~({"content":"hi","client_msg_id":"x","action":{"type":"sex_together","remain_clothing":{"active":"custom"}}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: action.remain_clothing: data did not match any variant of untagged enum RemainClothingDto at line 1 column 106)~",
    },
    {.id = "action_remain_seq",
     .body = R"~({"content":"hi","client_msg_id":"x","action":{"type":"sex_together","remain_clothing":["half_naked"]}})~",
     .status = 0,
     .expected = R"~({"action":{"remain_clothing":{"active":"half_naked"},"type":"sex_together"},"affinity_scope":null,"audit":null,"image":null,"image_url":null,"memory_scope":null,"prompt_traits":null,"reply_to_message_id":null,"tier":null,"user_country":null,"user_region":null,"user_timezone":null})~",
    },
    {.id = "action_seq",
     .body = R"~({"content":"hi","client_msg_id":"x","action":["kiss"]})~",
     .status = 0,
     .expected = R"~({"action":{"type":"kiss"},"affinity_scope":null,"audit":null,"image":null,"image_url":null,"memory_scope":null,"prompt_traits":null,"reply_to_message_id":null,"tier":null,"user_country":null,"user_region":null,"user_timezone":null})~",
    },
    {.id = "byok_unknown_field",
     .body = R"~({"content":"hi","client_msg_id":"x","byok":{"providers":{},"model":"m","zzz":1}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: byok.zzz: unknown field `zzz`, expected one of `providers`, `model`, `fallback`, `retry_depth`, `output_regex`, `fallback_to_platform` at line 1 column 76)~",
    },
    {.id = "byok_missing_model",
     .body = R"~({"content":"hi","client_msg_id":"x","byok":{"providers":{}}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: byok: missing field `model` at line 1 column 59)~",
    },
    {.id = "byok_provider_unknown",
     .body = R"~({"content":"hi","client_msg_id":"x","byok":{"providers":{"p":{"chat":"c","api_key":"k","x":1}},"model":"m"}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: byok.providers.p.x: unknown field `x`, expected one of `chat`, `api_key`, `headers` at line 1 column 90)~",
    },
    {.id = "byok_model_bad",
     .body = R"~({"content":"hi","client_msg_id":"x","byok":{"providers":{},"model":5}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: byok.model: data did not match any variant of untagged enum ByokModel at line 1 column 69)~",
    },
    {.id = "byok_fallback_bad",
     .body = R"~({"content":"hi","client_msg_id":"x","byok":{"providers":{},"model":"m","fallback":{"a":1}}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: byok.fallback: data did not match any variant of untagged enum ByokFallback at line 1 column 90)~",
    },
    {.id = "byok_weighted_string",
     .body = R"~({"content":"hi","client_msg_id":"x","byok":{"providers":{},"model":{"m":"x"}}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: byok.model: data did not match any variant of untagged enum ByokModel at line 1 column 77)~",
    },
    {.id = "byok_rule_unknown",
     .body = R"~({"content":"hi","client_msg_id":"x","byok":{"providers":{},"model":"m","output_regex":[{"pattern":"x","y":1}]}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: byok.output_regex[0].y: unknown field `y`, expected one of `pattern`, `replacement`, `models` at line 1 column 105)~",
    },
    {.id = "byok_retry_negative",
     .body = R"~({"content":"hi","client_msg_id":"x","byok":{"providers":{},"model":"m","retry_depth":-1}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: byok.retry_depth: invalid value: integer `-1`, expected u32 at line 1 column 87)~",
    },
    {.id = "byok_headers_type",
     .body = R"~({"content":"hi","client_msg_id":"x","byok":{"providers":{"p":{"chat":"c","api_key":"k","headers":{"a":1}}},"model":"m"}})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: byok.providers.p.headers.a: invalid type: integer `1`, expected a string at line 1 column 103)~",
    },
    {.id = "byok_providers_dup",
     .body = R"~({"content":"hi","client_msg_id":"x","byok":{"providers":{"p":{"chat":"c","api_key":"k"},"p":{"chat":"d","api_key":"j"}},"model":"m","fallback_to_platform":false}})~",
     .status = 0,
     .expected = R"~({"action":null,"affinity_scope":null,"audit":null,"byok":{"fallback_to_platform":false},"image":null,"image_url":null,"memory_scope":null,"prompt_traits":null,"reply_to_message_id":null,"tier":null,"user_country":null,"user_region":null,"user_timezone":null})~",
    },
    {.id = "character_type",
     .body = R"~({"content":"hi","client_msg_id":"x","character":1})~",
     .status = 422,
     .expected = R"~(Failed to deserialize the JSON body into the target type: character: invalid type: integer `1`, expected a string at line 1 column 49)~",
    },
});
// clang-format on

} // namespace

TEST_CASE("stream::request_decoding_matches_serde") {
  // The executable reads with serde_json's `raw_value` key rule on, as upstream's does.
  const RawValueKey raw_value_key;
  for (const DecodeCase& c : kDecodeCases) {
    INFO(c.id);
    const auto req = decode(c.body);
    if (c.status == 0) {
      INFO((req ? std::string{} : req.error().body));
      REQUIRE(req.has_value());
      CHECK(params_text(*req) == c.expected);
    } else {
      REQUIRE(!req.has_value());
      CHECK(req.error() == http::Rejection{.status = c.status, .body = std::string{c.expected}});
    }
  }

  // The fields the params leave out, and those they keep only in part.
  const StreamSendRequest full = must_decode(kDecodeCases[0].body);
  REQUIRE(full.byok.has_value());
  const byok::ByokRequest full_byok = full.byok.value_or(byok::ByokRequest{});
  CHECK(full.content == "你好");
  CHECK(full.client_msg_id == "01JABCDEFGHJKMNPQRSTVWXYZ0");
  CHECK(full.character == "sealed");
  CHECK(full.outfit == " summer dress ");
  CHECK(full.user_gender == Value("female"));
  CHECK(full_byok ==
        byok::ByokRequest{
            .providers = {{"mine",
                           byok::ByokProvider{
                               .chat = "https://llm.example/v1/chat/completions",
                               .api_key = "k",
                               .headers = std::map<std::string, std::string>{{"x-a", "1"}}}}},
            .model = byok::ByokModel{.value = std::map<std::string, double>{{"m@mine", 2.5}}},
            .fallback = byok::ByokFallback{.value = std::vector<std::string>{"n@mine"}},
            .retry_depth = 1,
            .output_regex =
                std::vector<byok::ByokRegexRule>{
                    {.pattern = "x+", .replacement = "", .models = std::vector<std::string>{"m"}}},
            .fallback_to_platform = true,
        });
  // A duplicate provider keeps the last, as a `BTreeMap` insert does.
  const StreamSendRequest dup = must_decode(
      R"({"content":"hi","client_msg_id":"x","byok":{"providers":{"p":{"chat":"c","api_key":"k"},"p":{"chat":"d","api_key":"j"}},"model":"m"}})");
  const byok::ByokRequest dup_byok = dup.byok.value_or(byok::ByokRequest{});
  CHECK(dup_byok.providers.at("p").chat == "d");
  CHECK(dup_byok.model == byok::ByokModel{.value = std::string{"m"}});
  // A struct read from a sequence takes its fields in declaration order.
  const StreamSendRequest seq = must_decode(R"(["hi","x",null,null,"gold"])");
  CHECK(seq.tier == "gold");
}

TEST_CASE("stream::queue_params_json_has_upstream_keys") {
  // Every key but `user_gender`, `outfit` and `byok` is written, a none as `null`; the value's
  // keys come out in byte order.
  CHECK(eros::core::json::value_text(routes::to_value(QueuedTurnParams{})) ==
        R"({"action":null,"affinity_scope":null,"audit":null,"image":null,"image_url":null,)"
        R"("memory_scope":null,"prompt_traits":null,"reply_to_message_id":null,"tier":null,)"
        R"("user_country":null,"user_region":null,"user_timezone":null})");

  // Every field set, built directly.
  routes::UserActionDto action;
  action.kind = routes::UserActionKind::Date;
  action.duration = eros::core::DateDuration::Short;
  action.place = "park";
  action.content = "walk";
  action.amount_usd = 0.1;
  action.quantity = 7;
  const QueuedTurnParams every{
      .tier = "gold",
      .memory_scope = eros::core::MemoryScope::RelationshipOnly,
      .affinity_scope = routes::AffinityScopeDto{.value = routes::AffinityScopeName::Chemistry},
      .prompt_traits = std::vector<routes::PromptTraitDto>{{.tag = "a", .text = "b\n\"c\""}},
      .audit =
          routes::LlmAuditDto{
              .user = std::nullopt,
              .session_id = "s",
              .metadata = std::map<std::string, Value>{{"z", Value(1)}},
          },
      .image_url = "https://x.example/p.png",
      .image =
          routes::ImageReplyParams{
              .force = true,
              .style = eros::llm::model_config::StyleKey::SemiRealistic,
              .aspect_ratio = std::nullopt,
              .prompt_variant = std::nullopt,
          },
      .reply_to_message_id = id("67e55044-10b1-426f-9247-bb680e5fe0c8"),
      .user_timezone = "Europe/Amsterdam",
      .user_country = "NL",
      .user_region = std::nullopt,
      .user_gender = routes::UserGender::Male,
      .action = action,
      .outfit = "coat",
      .byok = byok::QueuedByok{.fallback_to_platform = false},
  };
  CHECK(eros::core::json::value_text(routes::to_value(every)) ==
        R"({"action":{"amount_usd":0.1,"content":"walk","duration":"short","place":"park",)"
        R"("quantity":7,"type":"date"},"affinity_scope":"chemistry","audit":{"metadata":{"z":1},)"
        R"("session_id":"s","user":null},"byok":{"fallback_to_platform":false},"image":)"
        R"({"aspect_ratio":null,"force":true,"prompt_variant":null,"style":"semi_realistic"},)"
        R"("image_url":"https://x.example/p.png","memory_scope":"relationship_only","outfit":)"
        R"("coat","prompt_traits":[{"tag":"a","text":"b\n\"c\""}],"reply_to_message_id":)"
        R"("67e55044-10b1-426f-9247-bb680e5fe0c8","tier":"gold","user_country":"NL",)"
        R"("user_gender":"male","user_region":null,"user_timezone":"Europe/Amsterdam"})");

  // Built from requests as the handler builds them: the raw locale values bounded, the outfit
  // validated, the gender read, and only `fallback_to_platform` of `byok`.
  for (const std::string_view which : {"full", "every_action_field", "minimal", "skipped_params"}) {
    for (const DecodeCase& c : kDecodeCases) {
      if (c.id == which) {
        INFO(c.id);
        const StreamSendRequest req = must_decode(c.body);
        CHECK(params_text(req) == c.expected);
        CHECK(read_params(params_text(req)) == routes::queued_params(req));
      }
    }
  }
  CHECK(read_params(eros::core::json::value_text(routes::to_value(every))) == every);
}

TEST_CASE("stream::queue_params_are_read_leniently_but_typed") {
  // A row of an older engine has fewer keys, and one of a newer engine more.
  CHECK(read_params("{}") == QueuedTurnParams{});
  CHECK(read_params(R"({"tier":"gold","later":[1]})") == [] {
    QueuedTurnParams out;
    out.tier = "gold";
    return out;
  }());
  CHECK(read_params(R"({"byok":{"fallback_to_platform":true}})")->byok ==
        byok::QueuedByok{.fallback_to_platform = true});
  const auto refused = [](std::string_view text) {
    const auto params = read_params(text);
    REQUIRE_FALSE(params.has_value());
    return params.error();
  };
  CHECK(refused(R"({"tier":7})") == "invalid type: integer `7`, expected a string");
  CHECK(refused(R"({"byok":{}})") == "missing field `fallback_to_platform`");
  CHECK(refused(R"({"user_gender":"other"})") ==
        "unknown variant `other`, expected `male` or `female`");
  CHECK(refused("7") == "invalid type: integer `7`, expected struct QueuedTurnParams");
}

namespace {

void answers(const AppError& error, unsigned status, std::string_view body) {
  const http::Response response = eros::server::into_response(error);
  CHECK(response.status == status);
  CHECK(response.body == body);
  REQUIRE(response.headers.size() == 1);
  CHECK(response.headers[0] == http::Header{.name = "content-type", .value = "application/json"});
}

template <class T>
void refused(const std::expected<T, AppError>& result, unsigned status, std::string_view body) {
  REQUIRE(!result.has_value());
  answers(result.error(), status, body);
}

// The body of a stream pre-error with no original message id.
std::string pre_body(std::string_view code, std::string_view message, std::string_view user) {
  std::string out = R"({"code":)";
  eros::core::json::write_string(code, out);
  out += R"(,"message":)";
  eros::core::json::write_string(message, out);
  out += R"(,"user_message":)";
  eros::core::json::write_string(user, out);
  return out + "}";
}

StreamSendRequest request(std::string_view extra = "") {
  return must_decode(
      std::format(R"({{"content":"hi","client_msg_id":"01JABCDEFGHJKMNPQRSTVWXYZ0"{}}})", extra));
}

// `validate_prompt_traits` and `validate_llm_audit` as the stream handler maps their refusals.
AppError invalid_payload(const AppError& error) {
  return byok::pre_error(400, "invalid_payload", eros::server::to_string(error));
}

boost::beast::http::request_header<> headers(std::string_view name, std::string_view value) {
  boost::beast::http::request_header<> head;
  head.set(name, value);
  return head;
}

} // namespace

TEST_CASE("stream::error_bodies_are_upstream_shapes") {
  answers(AppError::not_found("x"), 404, R"({"error":"not_found","message":"not found: x"})");
  answers(AppError::unauthorized("x"), 401,
          R"({"error":"unauthorized","message":"unauthorized: x"})");
  answers(AppError::bad_request("x"), 400, R"({"error":"bad_request","message":"bad request: x"})");
  answers(AppError::forbidden("x"), 403, R"({"error":"forbidden","message":"forbidden: x"})");
  answers(AppError::conflict("x"), 409, R"({"error":"conflict","message":"conflict: x"})");
  answers(AppError::unprocessable("x"), 422,
          R"({"error":"unprocessable","message":"unprocessable: x"})");
  answers(AppError::not_implemented("x"), 501,
          R"({"error":"not_implemented","message":"not implemented: x"})");
  answers(AppError::too_many_requests("x"), 429,
          R"({"error":"too_many_requests","message":"too many requests: x"})");
  answers(AppError::internal("x"), 500, R"({"error":"internal","message":"internal: x"})");
  answers(AppError::sqlx(eros::store::Error{
              .kind = eros::store::ErrorKind::RowNotFound,
              .message = {},
              .database = std::nullopt,
          }),
          500,
          R"({"error":"internal","message":"no rows returned by a query that expected to return )"
          R"(at least one row"})");
  answers(AppError::json(eros::core::json::DecodeError{
              .message = "expected value",
              .line = 1,
              .column = 2,
              .category = eros::core::json::Category::Syntax,
          }),
          500, R"({"error":"internal","message":"expected value at line 1 column 2"})");
  // The original message id sits between `message` and `user_message`.
  answers(AppError::stream_pre(StreamPreError{
              .status = 409,
              .code = "duplicate_in_progress",
              .message = "same (session_id, client_msg_id) is still generating",
              .user_message = "上一条消息正在处理中，请稍候",
              .original_user_message_id = id("67e55044-10b1-426f-9247-bb680e5fe0c8"),
          }),
          409,
          R"({"code":"duplicate_in_progress","message":"same (session_id, client_msg_id) is still )"
          R"(generating","original_user_message_id":"67e55044-10b1-426f-9247-bb680e5fe0c8",)"
          R"("user_message":"上一条消息正在处理中，请稍候"})");
  CHECK(eros::server::to_string(AppError::stream_pre(StreamPreError{
            .status = 429,
            .code = "rate_limited",
            .message = "m",
            .user_message = "u",
            .original_user_message_id = std::nullopt})) == "stream pre-error: rate_limited");
}

TEST_CASE("stream::a_provider_failure_keeps_its_status") {
  using eros::llm::failure::AttemptFailure;
  using eros::llm::failure::GatewayError;
  using eros::llm::failure::GatewayKind;
  using eros::llm::failure::UpstreamAttempt;
  const eros::server::http::Response overloaded = into_response(AppError::upstream({
      .value =
          UpstreamAttempt{
              .task = "t",
              .model = "m",
              .http_status = 529,
              .provider_code = "overloaded",
              .error_type = "provider_overloaded",
              .retry_after_s = 30,
              .message = "try later",
          },
  }));
  CHECK(overloaded.status == 529);
  CHECK(overloaded.body ==
        R"({"error":"upstream","error_type":"provider_overloaded","message":"upstream failure: )"
        R"(try later","provider_code":"overloaded","retryable":true,"upstream_status":529})");
  CHECK(std::ranges::any_of(overloaded.headers, [](const auto& header) {
    return header.name == "retry-after" && header.value == "30";
  }));

  const auto gateway = [](GatewayKind kind, unsigned status, std::string_view name) {
    answers(AppError::upstream({
                .value = GatewayError{.task = "t", .kind = kind, .message = "x"},
            }),
            status,
            std::format(R"({{"error":"upstream","gateway_kind":"{}","message":"upstream )"
                        R"(failure: x","retryable":true}})",
                        name));
  };
  gateway(GatewayKind::OpenTimeout, 504, "open_timeout");
  gateway(GatewayKind::TotalTimeout, 504, "total_timeout");
  gateway(GatewayKind::Transport, 502, "transport");
  gateway(GatewayKind::ChainExhausted, 502, "chain_exhausted");
}

TEST_CASE("stream::validation_errors_have_upstream_bodies") {
  // `validate_payload`, check by check, in upstream's order.
  CHECK(routes::validate_payload(request()).has_value());
  refused(routes::validate_payload(must_decode(R"({"content":"","client_msg_id":"x"})")), 422,
          R"({"code":"unprocessable","message":"content must not be empty",)"
          R"("user_message":"请输入一条消息"})");
  // An image or an action lets the content be empty; a forced image does not.
  CHECK(
      routes::validate_payload(
          must_decode(
              R"({"content":"","client_msg_id":"01JABCDEFGHJKMNPQRSTVWXYZ0","action":{"type":"kiss"}})"))
          .has_value());
  CHECK(
      routes::validate_payload(
          must_decode(
              R"({"content":"","client_msg_id":"01JABCDEFGHJKMNPQRSTVWXYZ0","image_url":"https://a.example"})"))
          .has_value());
  refused(routes::validate_payload(
              must_decode(R"({"content":"","client_msg_id":"x","image":{"force":true}})")),
          422,
          R"({"code":"unprocessable","message":"content must not be empty",)"
          R"("user_message":"请输入一条消息"})");
  refused(routes::validate_payload(request(R"(,"action":{"type":"give"})")), 422,
          R"({"code":"unprocessable","message":"action.item is required for give",)"
          R"("user_message":"动作无效"})");
  refused(routes::validate_payload(request(R"(,"outfit":"a\nb")")), 422,
          R"({"code":"unprocessable","message":"outfit must not contain line-break or control )"
          R"(characters","user_message":"穿着无效"})");
  refused(routes::validate_payload(request(std::format(R"(,"outfit":"{}")", std::string(65, 'x')))),
          422,
          R"({"code":"unprocessable","message":"outfit must be 1..=64 chars after trim",)"
          R"("user_message":"穿着无效"})");
  CHECK(routes::validate_payload(request(R"(,"outfit":"   ")")).has_value());
  refused(routes::validate_payload(request(R"(,"action":{"type":"ask_wear"},"outfit":"coat")")),
          422,
          R"({"code":"unprocessable","message":"action ask_wear takes no outfit",)"
          R"("user_message":"动作无效"})");
  refused(routes::validate_payload(request(
              R"(,"action":{"type":"ask_wear_accessory","accessory":"hat"},"outfit":"coat")")),
          422,
          R"({"code":"unprocessable","message":"action ask_wear_accessory takes no outfit",)"
          R"("user_message":"动作无效"})");
  CHECK(routes::validate_payload(request(R"(,"action":{"type":"ask_wear"},"outfit":" ")"))
            .has_value());
  refused(routes::validate_payload(request(R"(,"image_url":"ftp://a.example/x.png")")), 422,
          R"({"code":"unprocessable","message":"image_url must be an absolute http(s) URL with a )"
          R"(host and <= 2048 chars","user_message":"图片链接无效"})");
  for (const std::string_view url : {"https://", "https://a b", "http:///x", "https://?q"}) {
    INFO(url);
    CHECK(!routes::image_url_is_valid(url));
  }
  CHECK(routes::image_url_is_valid("http://a?q"));
  CHECK(!routes::image_url_is_valid("https://a/" + std::string(2039, 'x')));
  CHECK(routes::image_url_is_valid("https://a/" + std::string(2038, 'x')));
  refused(routes::validate_payload(request(R"(,"image":{"aspect_ratio":"2:1"})")), 422,
          R"({"code":"unprocessable","message":"unsupported aspect_ratio",)"
          R"("user_message":"不支持的画幅比例"})");
  CHECK(routes::validate_payload(request(R"(,"image":{"aspect_ratio":"16:9"})")).has_value());

  // `validate_send_basics`: the content cap counts characters, the id bytes.
  StreamSendRequest long_content = request();
  long_content.content = std::string(4097, 'a');
  refused(routes::validate_payload(long_content), 422,
          R"({"code":"unprocessable","message":"content exceeds 4096 chars",)"
          R"("user_message":"消息过长，请缩短后重试"})");
  std::string cjk;
  for (int i = 0; i < 4096; ++i) {
    cjk += "字";
  }
  CHECK(routes::validate_send_basics(cjk, "01JABCDEFGHJKMNPQRSTVWXYZ0", std::nullopt).has_value());
  constexpr std::string_view kShortId =
      R"({"code":"invalid_payload","message":"client_msg_id must be 26..=36 chars",)"
      R"("user_message":"请求无效"})";
  refused(routes::validate_send_basics("hi", std::string(25, 'a'), std::nullopt), 400, kShortId);
  refused(routes::validate_send_basics("hi", std::string(37, 'a'), std::nullopt), 400, kShortId);
  CHECK(routes::validate_send_basics("hi", std::string(36, '~'), std::nullopt).has_value());
  constexpr std::string_view kBadId =
      R"({"code":"invalid_payload","message":"client_msg_id must be ASCII printable, no )"
      R"(whitespace","user_message":"请求无效"})";
  refused(routes::validate_send_basics("hi", "01JABCDEFGHJKMNPQRSTVWXY 0", std::nullopt), 400,
          kBadId);
  refused(routes::validate_send_basics("hi", "01JABCDEFGHJKMNPQRSTVWXYé", std::nullopt), 400,
          kBadId);
  constexpr std::string_view kTier =
      R"({"code":"invalid_payload","message":"tier must match [a-z0-9_]{1,32}",)"
      R"("user_message":"请求无效"})";
  refused(routes::validate_payload(request(R"(,"tier":"Gold")")), 400, kTier);
  refused(routes::validate_tier(std::string{}), 400, kTier);
  refused(routes::validate_tier(std::string(33, 'a')), 400, kTier);
  CHECK(routes::validate_tier(std::string(32, '_')).has_value());
  // The first failure wins: the content check comes before the tier's.
  refused(routes::validate_payload(must_decode(R"({"content":"","client_msg_id":"x","tier":"X"})")),
          422,
          R"({"code":"unprocessable","message":"content must not be empty",)"
          R"("user_message":"请输入一条消息"})");

  // `validate_image_capability`.
  const auto none = eros::llm::model_config::ModelConfig::from_toml_str("").value();
  const auto composer =
      eros::llm::model_config::ModelConfig::from_toml_str("[tasks.chat_image_prompt_compose]\n")
          .value();
  const StreamSendRequest forced = request(R"(,"image":{"force":true})");
  refused(
      routes::validate_image_capability(forced, none), 422,
      R"({"code":"unprocessable","message":"image.force requires )"
      R"([tasks.chat_image_prompt_compose] to be configured","user_message":"该服务未启用图片回复"})");
  CHECK(routes::validate_image_capability(forced, composer).has_value());
  CHECK(routes::validate_image_capability(request(R"(,"image":{})"), none).has_value());

  // `validate_prompt_traits`: a `BadRequest`, which the stream handler answers as
  // `invalid_payload` with the error's Display.
  const auto traits = [](std::string_view json) {
    return must_decode(
               std::format(R"({{"content":"hi","client_msg_id":"x","prompt_traits":{}}})", json))
        .prompt_traits.value();
  };
  const auto nine = traits(R"([{"tag":"a","text":"b"},{"tag":"a","text":"b"},{"tag":"a","text":"b"},
    {"tag":"a","text":"b"},{"tag":"a","text":"b"},{"tag":"a","text":"b"},{"tag":"a","text":"b"},
    {"tag":"a","text":"b"},{"tag":"a","text":"b"}])");
  const auto too_many = routes::validate_prompt_traits(nine);
  refused(too_many, 400,
          R"~({"error":"bad_request","message":"bad request: too many prompt_traits (max 8)"})~");
  answers(invalid_payload(too_many.error()), 400,
          R"~({"code":"invalid_payload","message":"bad request: too many prompt_traits (max 8)",)~"
          R"("user_message":"请求无效"})");
  const auto trait_message = [&](std::string_view json) {
    const auto result = routes::validate_prompt_traits(traits(json));
    REQUIRE(!result.has_value());
    return eros::server::to_string(result.error());
  };
  CHECK(trait_message(R"([{"tag":"","text":"b"}])") ==
        "bad request: prompt_traits[0].tag must be 1..=32 chars");
  CHECK(trait_message(std::format(R"([{{"tag":"{}","text":"b"}}])", std::string(33, 'a'))) ==
        "bad request: prompt_traits[0].tag must be 1..=32 chars");
  CHECK(trait_message(R"([{"tag":"Tone","text":"b"}])") ==
        "bad request: prompt_traits[0].tag must match [a-z0-9_]+");
  CHECK(trait_message(R"([{"tag":"a","text":"b"},{"tag":"b","text":" \u3000 "}])") ==
        "bad request: prompt_traits[1].text must not be blank");
  CHECK(trait_message(std::format(R"([{{"tag":"a","text":"{}"}}])", std::string(2001, 'x'))) ==
        "bad request: prompt_traits[0].text exceeds 2000 chars after trim");
  CHECK(trait_message(R"([{"tag":"a","text":"a\tb"}])") ==
        "bad request: prompt_traits[0].text must not contain line-break or control characters");
  CHECK(trait_message(R"([{"tag":"a","text":"a\u2029b"}])") ==
        "bad request: prompt_traits[0].text must not contain line-break or control characters");
  CHECK(trait_message(R"([{"tag":"a","text":"a\u0085b"}])") ==
        "bad request: prompt_traits[0].text must not contain line-break or control characters");
  const auto trimmed = routes::validate_prompt_traits(
      traits(std::format(R"([{{"tag":"a_1","text":"  {}  "}}])", std::string(2000, 'x'))));
  REQUIRE(trimmed.has_value());
  CHECK(trimmed->at(0) == eros::core::PromptTrait{.tag = "a_1", .text = std::string(2000, 'x')});

  // `validate_llm_audit`.
  const auto audit = [](std::string_view json) {
    return must_decode(std::format(R"({{"content":"hi","client_msg_id":"x","audit":{}}})", json))
        .audit;
  };
  const auto absent = routes::validate_llm_audit(std::nullopt);
  REQUIRE(absent.has_value());
  CHECK(!absent->has_value());
  const auto long_user =
      routes::validate_llm_audit(audit(std::format(R"({{"user":"{}"}})", std::string(257, 'u'))));
  refused(long_user, 400,
          R"({"error":"bad_request","message":"bad request: audit.user exceeds 256 chars"})");
  answers(invalid_payload(long_user.error()), 400,
          R"({"code":"invalid_payload","message":"bad request: audit.user exceeds 256 chars",)"
          R"("user_message":"请求无效"})");
  const auto audit_message = [&](const std::string& json) {
    const auto result = routes::validate_llm_audit(audit(json));
    REQUIRE(!result.has_value());
    return eros::server::to_string(result.error());
  };
  CHECK(audit_message(std::format(R"({{"session_id":"{}"}})", std::string(257, 's'))) ==
        "bad request: audit.session_id exceeds 256 chars");
  std::string seventeen = "{";
  for (int i = 0; i < 17; ++i) {
    seventeen += std::format(R"({}"k{}":"v")", i == 0 ? "" : ",", i);
  }
  CHECK(audit_message(std::format(R"({{"metadata":{}}}}})", seventeen)) ==
        "bad request: audit.metadata exceeds 16 keys");
  CHECK(audit_message(R"({"metadata":{"":"v"}})") ==
        "bad request: audit.metadata key length must be 1..=64");
  CHECK(audit_message(std::format(R"({{"metadata":{{"{}":"v"}}}})", std::string(65, 'k'))) ==
        "bad request: audit.metadata key length must be 1..=64");
  CHECK(audit_message(R"({"metadata":{"a b":"v"}})") ==
        "bad request: audit.metadata key 'a b' must match [A-Za-z0-9_.-]");
  CHECK(audit_message(R"({"metadata":{"b":"v","a":1}})") ==
        "bad request: audit.metadata['a'] must be a string value");
  CHECK(audit_message(std::format(R"({{"metadata":{{"k":"{}"}}}})", std::string(513, 'v'))) ==
        "bad request: audit.metadata['k'] exceeds 512 chars");
  const auto kept = routes::validate_llm_audit(audit(R"({"user":"u","metadata":{"A.b-c_9":"v"}})"));
  REQUIRE(kept.has_value());
  CHECK(kept->value_or(eros::core::LlmAudit{}) ==
        eros::core::LlmAudit{.user = "u",
                             .session_id = std::nullopt,
                             .metadata = std::map<std::string, Value>{{"A.b-c_9", Value("v")}}});
}

// `UserActionDto::to_core`, each refusal answered by `validate_payload` as a 422 `动作无效`.
TEST_CASE("stream::action_validation_matches_upstream") {
  struct Case {
    std::string_view action;
    std::string_view message;
  };
  const std::string long_place = std::string(41, 'p');
  const std::vector<Case> cases{
      {
          .action = R"({"type":"kiss","style":"jazz"})",
          .message =
              "action.style is only for ask_dancing, dance_together, dance_naked_together and "
              "ask_wear",
      },
      {
          .action = R"({"type":"give","style":"jazz"})",
          .message =
              "action.style is only for ask_dancing, dance_together, dance_naked_together and "
              "ask_wear",
      },
      {
          .action = R"({"type":"kiss","accessory":"hat"})",
          .message = "action.accessory is only for ask_wear_accessory",
      },
      {.action = R"({"type":"give"})", .message = "action.item is required for give"},
      {
          .action = R"({"type":"give","item":"cash"})",
          .message = "action.item cash is not accepted; use tip",
      },
      {
          .action = R"({"type":"give","item":"tea","quantity":0})",
          .message = "action.quantity must be 1..=99",
      },
      {
          .action = R"({"type":"give","item":"tea","quantity":100})",
          .message = "action.quantity must be 1..=99",
      },
      {
          .action = R"({"type":"give","item":"tea","name":"   "})",
          .message = "action.name must be 1..=32 chars after trim",
      },
      {
          .action = R"({"type":"give","item":"tea","name":"a\u0007"})",
          .message = "action.name must not contain line-break or control characters",
      },
      {
          .action = R"({"type":"ask_dancing","style":"waltz"})",
          .message = "action.style is not a dance style: \"waltz\"",
      },
      {
          .action = R"({"type":"ask_dancing","style":"a\"b"})",
          .message = R"(action.style is not a dance style: "a\"b")",
      },
      {
          .action = R"({"type":"dance_together","style":"custom"})",
          .message = "action.name is required with style \"custom\"",
      },
      {
          .action = R"({"type":"dance_naked_together","name":"x"})",
          .message = "action.name goes with style \"custom\" only",
      },
      {
          .action = R"({"type":"dance_together","style":"custom","name":" "})",
          .message = "action.name must be 1..=32 chars after trim",
      },
      {
          .action = R"({"type":"ask_wear","style":"cape"})",
          .message = "action.style is not a wear style: \"cape\"",
      },
      {
          .action = R"({"type":"ask_wear","style":"custom"})",
          .message = "action.name is required with style \"custom\"",
      },
      {
          .action = R"({"type":"ask_wear","style":"home","name":"x"})",
          .message = "action.name goes with style \"custom\" only",
      },
      {
          .action = R"({"type":"ask_wear_accessory","name":"x","accessory":"hat"})",
          .message = "action.name is not for ask_wear_accessory",
      },
      {
          .action = R"({"type":"ask_wear_accessory"})",
          .message = "action.accessory is required for ask_wear_accessory",
      },
      {
          .action = R"({"type":"sex_together","name":"a","name_base64":"YQ=="})",
          .message = "action.name and action.name_base64 are exclusive",
      },
      {
          .action = R"({"type":"sex_together","name_base64":"YQ"})",
          .message = "action.name_base64 must be base64",
      },
      {
          .action = R"({"type":"sex_together","name_base64":"YR=="})",
          .message = "action.name_base64 must be base64",
      },
      {
          .action = R"({"type":"sex_together","name_base64":"/w=="})",
          .message = "action.name_base64 must decode to UTF-8 text",
      },
      {
          .action = R"({"type":"sex_together","name_base64":"ICA="})",
          .message = "action.name_base64 must be 1..=100 chars after trim",
      },
      {
          .action = R"({"type":"sex_together","name":""})",
          .message = "action.name must be 1..=100 chars after trim",
      },
      {
          .action = R"({"type":"sex_together","remain_clothing":{"active":{"custom":""}}})",
          .message = "action.remain_clothing.custom must be 1..=100 chars after trim",
      },
      {
          .action =
              R"({"type":"sex_together","remain_clothing":{"passive":{"custom_base64":"!"}}})",
          .message = "action.remain_clothing.custom_base64 must be base64",
      },
      {
          .action =
              R"({"type":"sex_together","remain_clothing":{"passive":{"custom_base64":"Cg=="}}})",
          .message = "action.remain_clothing.custom_base64 must be 1..=100 chars after trim",
      },
      {
          .action = R"({"type":"custom_together"})",
          .message = "action.text is required for custom_together",
      },
      {
          .action = R"({"type":"custom","text":""})",
          .message = "action.text must be 1..=100 chars after trim",
      },
      {.action = R"({"type":"custom"})", .message = "action.text is required for custom"},
      {.action = R"({"type":"tip"})", .message = "action.amount_usd is required for tip"},
      {
          .action = R"({"type":"tip","amount_usd":0})",
          .message = "action.amount_usd must be a finite value in (0, 1000000000]",
      },
      {
          .action = R"({"type":"tip","amount_usd":1000000000.5})",
          .message = "action.amount_usd must be a finite value in (0, 1000000000]",
      },
      {.action = R"({"type":"gift","name":"x"})", .message = "action.kind is required for gift"},
      {.action = R"({"type":"gift","kind":"item"})", .message = "action.name is required for gift"},
      {
          .action = R"({"type":"gift","kind":"item","name":" "})",
          .message = "action.name must be 1..=64 chars after trim",
      },
      {.action = R"({"type":"date"})", .message = "action.duration is required for date"},
      {
          .action = R"({"type":"date","duration":"short"})",
          .message = "action.place is required for date",
      },
      {
          .action = R"({"type":"date","duration":"short","place":"p"})",
          .message = "action.content is required for date",
      },
      {
          .action = R"({"type":"kiss","fkk":false})",
          .message = "action.fkk is only for together actions and ask_wear",
      },
      {
          .action = R"({"type":"give","item":"tea","fkk":true})",
          .message = "action.fkk is only for together actions and ask_wear",
      },
  };
  for (const Case& c : cases) {
    INFO(c.action);
    refused(routes::validate_payload(request(std::format(R"(,"action":{})", c.action))), 422,
            pre_body("unprocessable", c.message, "动作无效"));
  }
  refused(routes::validate_payload(request(std::format(
              R"(,"action":{{"type":"date","duration":"mid","place":"{}","content":"c"}})",
              long_place))),
          422,
          R"({"code":"unprocessable","message":"action.place must be 1..=40 chars after trim",)"
          R"("user_message":"动作无效"})");

  const auto core_of = [](std::string_view action) {
    const auto req = request(std::format(R"(,"action":{})", action));
    auto core = req.action->to_core();
    INFO(action);
    INFO((core ? std::string{} : core.error()));
    REQUIRE(core.has_value());
    return std::move(*core);
  };
  using eros::core::UserAction;
  CHECK(core_of(R"({"type":"give","item":"tea","name":" green ","quantity":2})") ==
        UserAction{.value = UserAction::Give{
                       .item = eros::core::GivenItem::Tea, .name = "green", .quantity = 2}});
  CHECK(core_of(R"({"type":"give","item":"tea"})") ==
        UserAction{.value = UserAction::Give{
                       .item = eros::core::GivenItem::Tea, .name = std::nullopt, .quantity = 1}});
  CHECK(core_of(R"({"type":"kiss"})") == UserAction{.value = UserAction::Kiss{}});
  CHECK(core_of(R"({"type":"walk_together","fkk":true})") ==
        UserAction{.value = UserAction::WalkTogether{}});
  CHECK(core_of(R"({"type":"ask_wear","fkk":true})") == UserAction::ask_wear());
  CHECK(core_of(R"({"type":"dance_together","style":"custom","name":"x"})") ==
        UserAction{.value = UserAction::DanceTogether{.style = eros::core::DanceStyle::Custom,
                                                      .name = "x"}});
  CHECK(core_of(
            R"({"type":"sex_together","name_base64":"IOS9oOWlvSA=","active":"user",)"
            R"("remain_clothing":{"passive":{"custom_base64":"c2lsaw=="}},"protection":false})") ==
        UserAction{
            .value = UserAction::SexTogether{
                .name = "你好",
                .active = eros::core::Party::User,
                .remain_clothing =
                    eros::core::RemainClothing{
                        .value =
                            eros::core::RemainClothing::Sides{
                                .active = std::nullopt,
                                .passive =
                                    eros::core::SideClothing{
                                        .value = eros::core::SideClothing::Custom{._0 = "silk"}}}},
                .ignore_orientation = false,
                .protection = false}});
  CHECK(core_of(R"({"type":"sex_together","remain_clothing":true})") ==
        UserAction{
            .value = UserAction::SexTogether{
                .name = std::nullopt,
                .active = std::nullopt,
                .remain_clothing =
                    eros::core::RemainClothing{.value = eros::core::RemainClothing::Flag{true}},
                .ignore_orientation = false,
                .protection = true}});
  CHECK(core_of(R"({"type":"tip","amount_usd":1000000000})") ==
        UserAction{.value = UserAction::Tip{.amount_usd = 1e9}});
  CHECK(core_of(R"({"type":"gift","kind":"clothing","name":" scarf "})") ==
        UserAction{.value =
                       UserAction::Gift{.kind = eros::core::ItemKind::Clothing, .name = "scarf"}});
  CHECK(core_of(R"({"type":"date","duration":"mid","place":" p ","content":"c"})") ==
        UserAction{.value = UserAction::Date{
                       .duration = eros::core::DateDuration::Mid, .place = "p", .content = "c"}});
  CHECK(core_of(R"({"type":"ask_wear_accessory","accessory":"tattoo_sticker"})") ==
        UserAction{.value = UserAction::AskWearAccessory{
                       .accessory = eros::core::Accessory::TattooSticker}});
  CHECK(core_of(R"({"type":"custom_together","text":" swim "})") ==
        UserAction{.value = UserAction::CustomTogether{.text = "swim"}});
  CHECK(core_of(R"({"type":"date","duration":"short","place":"p","content":"c"})") ==
        UserAction{.value = UserAction::Date{
                       .duration = eros::core::DateDuration::Short, .place = "p", .content = "c"}});
  // Every kind names its own alternative.
  CHECK(core_of(R"({"type":"challenge_cooking"})") ==
        UserAction{.value = UserAction::ChallengeCooking{}});
  CHECK(core_of(R"({"type":"seafood_together"})") ==
        UserAction{.value = UserAction::SeafoodTogether{}});
}

// The `byok` and `character` admissions, and the validation of `byok`.
TEST_CASE("stream::byok_and_byoc_admission_bodies") {
  const std::string secret(32, 's');
  const std::vector<std::string_view> none;
  const std::vector<std::string_view> keys{secret};

  CHECK(byok::admit(none, headers("x-byok-caller-secret", secret)) ==
        std::unexpected(std::string_view{"byok is not enabled on this deployment"}));
  CHECK(byok::admit(keys, headers("x-other", secret)) ==
        std::unexpected(std::string_view{"byok caller secret missing or wrong"}));
  CHECK(byok::admit(keys, headers("X-Byok-Caller-Secret", secret)).has_value());

  auto env = std::make_shared<eros::server::config::Env>();
  const auto off_state = eros::server::testing::test_state({}, env);
  const auto with = [&](std::string_view json) {
    return must_decode(std::format(R"({{"content":"hi","client_msg_id":"x","byok":{}}})", json))
        .byok.value();
  };
  const auto good = with(R"({"providers":{"p":{"chat":"https://x","api_key":"k"}},"model":"m@p"})");
  const Uuid user = id("00000000-0000-0000-0000-0000000000c1");
  refused(byok::admit_and_prepare(off_state, headers("x-byok-caller-secret", secret), good, user),
          403,
          R"({"code":"byok_forbidden","message":"byok is not enabled on this deployment",)"
          R"("user_message":"请求无效"})");
  auto on_env = std::make_shared<eros::server::config::Env>();
  on_env->byok_caller_secret = secret;
  const auto on_state = eros::server::testing::test_state({}, on_env);
  refused(byok::admit_and_prepare(on_state, headers("x-byok-caller-secret", "wrong"), good, user),
          403,
          R"({"code":"byok_forbidden","message":"byok caller secret missing or wrong",)"
          R"("user_message":"请求无效"})");
  CHECK(byok::admit_and_prepare(on_state, headers("x-byok-caller-secret", secret), good, user)
            .has_value());
  refused(byok::admit_and_prepare(on_state, headers("x-byok-caller-secret", secret),
                                  with(R"({"providers":{},"model":"m@p"})"), user),
          400,
          R"({"code":"invalid_payload","message":"byok.providers: 1..=4 entries required",)"
          R"("user_message":"请求无效"})");

  byok::ByokRuntime guarded(false);
  byok::ByokRuntime open(true);
  const auto prepared = [&](std::string_view json) {
    const auto done = byok::prepare(with(json), guarded, user);
    return done ? std::string{} : done.error();
  };
  CHECK(prepared(R"({"providers":{"Big":{"chat":"https://x","api_key":"k"}},"model":"m@Big"})") ==
        "byok.providers: names must match [a-z0-9_]{1,32} and must not be `openrouter`");
  CHECK(prepared(R"({"providers":{"openrouter":{"chat":"https://x","api_key":"k"}},)"
                 R"("model":"m@openrouter"})") ==
        "byok.providers: names must match [a-z0-9_]{1,32} and must not be `openrouter`");
  CHECK(prepared(std::format(R"({{"providers":{{"p":{{"chat":"https://{}","api_key":"k"}}}},)"
                             R"("model":"m@p"}})",
                             std::string(2041, 'x'))) ==
        "byok.providers.p.chat: longer than 2048 bytes");
  // `check_url`, as reqwest's `Url` parses the text.
  const auto chat = [&](std::string_view url, bool allow_private) {
    const auto done = byok::prepare(
        with(std::format(R"({{"providers":{{"p":{{"chat":"{}","api_key":"k"}}}},"model":"m@p"}})",
                         url)),
        allow_private ? open : guarded, user);
    return done ? std::string{} : done.error();
  };
  CHECK(chat("not a url", false) == "byok.providers.p.chat: not a valid URL");
  CHECK(chat("ftp://x.example", true) == "byok.providers.p.chat: scheme must be https");
  CHECK(chat("http://x.example", false) == "byok.providers.p.chat: scheme must be https");
  CHECK(chat("http://x.example", true).empty());
  CHECK(chat("https://u:pw@x.example", false) ==
        "byok.providers.p.chat: credentials inside the URL are not accepted");
  CHECK(chat("https://u@x.example", false) ==
        "byok.providers.p.chat: credentials inside the URL are not accepted");
  constexpr std::array<std::string_view, 21> kPrivate{
      "https://127.0.0.1/v1",
      "https://127.0.0.1./v1",
      "https://127%2e0%2e0%2e1/",
      "https://0x7f.1/",
      "https://0177.0.0.1/",
      "https://2130706433/",
      "https://0.0.0.0/",
      "https://10.0.0.1/",
      "https://172.31.255.255/",
      "https://192.168.0.1/",
      "https://100.64.0.1/",
      "https://169.254.169.254/latest",
      "https://[::]/",
      "https://[::1]/",
      "https://[fe80::1]/",
      "https://[fc00::1]/",
      "https://[fd00:ec2::254]/",
      "https://[::ffff:192.168.0.1]/",
      "https://[::ffff:a9fe:a9fe]/",
      "https://[64:ff9b::7f00:1]/",
      "https://[ff02::1]/",
  };
  for (const std::string_view url : kPrivate) {
    INFO(url);
    CHECK(chat(url, false) == "byok.providers.p.chat: destination address not allowed");
    CHECK(chat(url, true).empty());
  }
  CHECK(chat("https://8.8.8.8/v1", false).empty());
  CHECK(prepared(R"({"providers":{"p":{"chat":"https://x","api_key":""}},"model":"m@p"})") ==
        "byok.providers.p.api_key: 1..=1024 bytes of valid header text required");
  CHECK(prepared(R"({"providers":{"p":{"chat":"https://x","api_key":"a\nb"}},"model":"m@p"})") ==
        "byok.providers.p.api_key: 1..=1024 bytes of valid header text required");
  CHECK(prepared(R"({"providers":{"p":{"chat":"https://x","api_key":"k","headers":)"
                 R"({"a":"1","b":"1","c":"1","d":"1","e":"1","f":"1","g":"1","h":"1","i":"1"}}},)"
                 R"("model":"m@p"})") == "byok.providers.p.headers: at most 8 entries");
  CHECK(prepared(std::format(R"({{"providers":{{"p":{{"chat":"https://x","api_key":"k",)"
                             R"("headers":{{"x-a":"{}"}}}}}},"model":"m@p"}})",
                             std::string(1025, 'v'))) ==
        "byok.providers.p.headers: value for `x-a` exceeds 1024 bytes");
  constexpr std::string_view kP = R"({"p":{"chat":"https://x","api_key":"k"}})";
  CHECK(prepared(std::format(R"({{"providers":{},"model":[]}})", kP)) ==
        "byok.model: 1..=8 entries required");
  CHECK(prepared(std::format(R"({{"providers":{},"model":"m"}})", kP)) ==
        "byok.model: every model must end in @<name> naming one of byok.providers");
  CHECK(prepared(std::format(R"({{"providers":{},"model":"m@q"}})", kP)) ==
        "byok.model: every model must end in @<name> naming one of byok.providers");
  CHECK(prepared(std::format(R"({{"providers":{},"model":"{}@p"}})", kP, std::string(255, 'm'))) ==
        "byok.model: every model is at most 256 bytes");
  CHECK(prepared(std::format(R"({{"providers":{},"model":{{"m@p":0}}}})", kP)) ==
        "byok.model: weights must be finite, greater than 0, and sum to a finite total");
  CHECK(prepared(std::format(R"({{"providers":{},"model":{{"m@p":1e308,"n@p":1e308}}}})", kP)) ==
        "byok.model: weights must be finite, greater than 0, and sum to a finite total");
  CHECK(prepared(std::format(R"({{"providers":{},"model":"m@p","fallback":)"
                             R"(["a@p","a@p","a@p","a@p","a@p","a@p","a@p","a@p","a@p"]}})",
                             kP)) == "byok.fallback: at most 8 entries");
  CHECK(prepared(std::format(R"({{"providers":{},"model":"m@p","fallback":"x"}})", kP)) ==
        "byok.fallback: every model must end in @<name> naming one of byok.providers");
  std::string rules = "[";
  for (int i = 0; i < 17; ++i) {
    rules += std::format(R"({}{{"pattern":"x"}})", i == 0 ? "" : ",");
  }
  rules += ']';
  CHECK(prepared(std::format(R"({{"providers":{},"model":"m@p","output_regex":{}}})", kP, rules)) ==
        "byok.output_regex: at most 16 rules");
  CHECK(
      prepared(std::format(R"({{"providers":{},"model":"m@p","output_regex":[{{"pattern":""}}]}})",
                           kP)) == "byok.output_regex[0].pattern: 1..=512 chars required");
  CHECK(prepared(std::format(R"({{"providers":{},"model":"m@p","output_regex":)"
                             R"([{{"pattern":"x","replacement":"{}"}}]}})",
                             kP, std::string(513, 'r'))) ==
        "byok.output_regex[0].replacement: at most 512 chars");
  CHECK(prepared(std::format(
            R"({{"providers":{},"model":"m@p","output_regex":)"
            R"([{{"pattern":"x","models":["a","b","c","d","e","f","g","h","i"]}}]}})",
            kP)) == "byok.output_regex[0].models: at most 8 entries of at most 256 bytes");
  CHECK(prepared(std::format(
                     R"({{"providers":{},"model":"m@p","output_regex":[{{"pattern":"(x"}}]}})", kP))
            .starts_with("byok.output_regex[0].pattern: "));
  CHECK(prepared(std::format(R"({{"providers":{},"model":"m@p","output_regex":)"
                             R"([{{"pattern":"x","replacement":"$1"}}]}})",
                             kP)) ==
        "byok.output_regex[0].replacement: must contain no `$` and be no longer in bytes than the "
        "shortest text the pattern can match");
  CHECK(prepared(std::format(
                     R"({{"providers":{},"model":{{"m@p":2,"n@p":1}},"fallback":["n@p"],)"
                     R"("retry_depth":0,"output_regex":[{{"pattern":"x+","replacement":"y"}}]}})",
                     kP))
            .empty());

  // `character`.
  refused(byoc::admit(none, headers("x-byoc-caller-secret", secret)), 403,
          R"({"code":"byoc_forbidden","message":"byoc is not enabled on this deployment",)"
          R"("user_message":"请求无效"})");
  refused(byoc::admit(keys, headers("x-byoc-caller-secret", secret + "x")), 403,
          R"({"code":"byoc_forbidden","message":"byoc caller secret missing or wrong",)"
          R"("user_message":"请求无效"})");
  const auto admitted = byoc::admit(keys, headers("x-byoc-caller-secret", secret));
  REQUIRE(admitted.has_value());
  CHECK(*admitted == secret);
  answers(byoc::unsupported("POST /x"), 400,
          R"({"code":"byoc_unsupported","message":"POST /x does not serve a BYOC instance",)"
          R"("user_message":"请求无效"})");
}

TEST_CASE("stream::slots_limit_three_per_user") {
  const auto slots = std::make_shared<StreamSlots>();
  const Uuid alice = id("00000000-0000-0000-0000-0000000000c1");
  const Uuid bob = id("00000000-0000-0000-0000-0000000000c2");
  // Takes `count` slots of `user`, all of which must be given.
  const auto take = [&](const Uuid& user, int count) {
    std::vector<eros::server::StreamSlotGuard> held;
    held.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
      if (auto guard = slots->try_acquire(user, routes::CONCURRENT_STREAMS_PER_USER)) {
        held.push_back(std::move(*guard));
      }
    }
    REQUIRE(held.size() == static_cast<std::size_t>(count));
    return held;
  };
  const auto refused_slot = [&](const Uuid& user) {
    return !slots->try_acquire(user, routes::CONCURRENT_STREAMS_PER_USER).has_value();
  };
  {
    auto held = take(alice, 3);
    // The fourth is refused; another user's is not.
    CHECK(refused_slot(alice));
    const auto other = take(bob, 1);
    // A released slot can be taken again, once.
    held.pop_back();
    auto again = take(alice, 1);
    CHECK(refused_slot(alice));
    // A guard moved from gives nothing back; the one it moved to does, once.
    eros::server::StreamSlotGuard moved = std::move(again.front());
    again.clear();
    CHECK(refused_slot(alice));
  }
  // A guard keeps its slots alive past the last other owner.
  std::optional<eros::server::StreamSlotGuard> orphan;
  {
    const auto short_lived = std::make_shared<StreamSlots>();
    orphan = short_lived->try_acquire(alice, 1);
  }
  CHECK(orphan.has_value());
  orphan.reset();

  // Four threads acquiring and releasing leave nothing held: three can be taken again, not four.
  std::vector<std::thread> threads;
  threads.reserve(4);
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 2000; ++i) {
        const auto guard = slots->try_acquire(alice, routes::CONCURRENT_STREAMS_PER_USER);
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  const auto held = take(alice, 3);
  CHECK(refused_slot(alice));
}

TEST_CASE("stream::send_session_errors_have_upstream_bodies", "[db]") {
  const eros::store::testing::TestDatabase database;
  asio::io_context io;
  const auto pool = eros::server::testing::run_until_done(
      io, eros::store::testing::seeded_pool(database.url(), R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('00000000-0000-0000-0000-0000000000d3', '00000000-0000-0000-0000-0000000000c1', NULL, 'group'),
  ('00000000-0000-0000-0000-0000000000d4', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'activity'),
  ('00000000-0000-0000-0000-0000000000d5', '00000000-0000-0000-0000-0000000000c1', NULL, 'text');
)"));
  const auto state = eros::server::testing::test_state(pool);
  const Uuid owner = id("00000000-0000-0000-0000-0000000000c1");
  const auto send = [&](std::string_view session, const Uuid& user) {
    return eros::server::testing::run_until_done(
        io, routes::resolve_send_session(state, id(session), user));
  };
  const auto text = [&](std::string_view session) {
    return eros::server::testing::run_until_done(
        io, routes::resolve_text_session(state, id(session), owner));
  };

  const auto found = send("00000000-0000-0000-0000-0000000000d1", owner);
  REQUIRE(found.has_value());
  CHECK(found->session.id == id("00000000-0000-0000-0000-0000000000d1"));
  CHECK(found->instance_id == id("00000000-0000-0000-0000-0000000000b1"));
  refused(
      send("00000000-0000-0000-0000-0000000000ff", owner), 404,
      R"({"code":"session_not_found","message":"session not found","user_message":"会话不存在"})");
  refused(send("00000000-0000-0000-0000-0000000000d1", id("00000000-0000-0000-0000-0000000000c2")),
          403,
          R"({"code":"session_forbidden","message":"session not owned by JWT user",)"
          R"("user_message":"无权访问该会话"})");
  refused(send("00000000-0000-0000-0000-0000000000d2", owner), 409,
          R"({"code":"wrong_channel","message":"session is a voice-channel session",)"
          R"("user_message":"该会话是语音会话"})");
  refused(send("00000000-0000-0000-0000-0000000000d3", owner), 409,
          R"({"code":"wrong_channel","message":"session is a group-channel session",)"
          R"("user_message":"该会话是群聊"})");
  // A date's session is a send route's; the text routes refuse it.
  CHECK(send("00000000-0000-0000-0000-0000000000d4", owner).has_value());
  refused(text("00000000-0000-0000-0000-0000000000d4"), 409,
          R"({"code":"wrong_channel","message":"session is a activity-channel session",)"
          R"("user_message":"会话类型不匹配"})");
  refused(send("00000000-0000-0000-0000-0000000000d5", owner), 500,
          R"({"code":"internal","message":"session has no instance_id",)"
          R"("user_message":"服务出现问题，请稍后再试"})");
}

// `Path<Uuid>`, which the stream route extracts before anything else of the request.
TEST_CASE("stream::path_uuid_matches_axum") {
  const auto with = [](std::string segment) {
    return http::Request{
        .head = {},
        .params = {{"session_id", std::move(segment)}},
        .read_body = {},
        .user = std::nullopt,
    };
  };
  CHECK(http::path_uuid(with("67e55044-10b1-426f-9247-bb680e5fe0c8"), "session_id") ==
        id("67e55044-10b1-426f-9247-bb680e5fe0c8"));
  // Percent-decoded first; a `%` not followed by two hex digits is itself.
  CHECK(http::path_uuid(with("67e55044-10b1-426f-9247-bb680e5fe0c%38"), "session_id") ==
        id("67e55044-10b1-426f-9247-bb680e5fe0c8"));
  CHECK(http::path_uuid(with("%zz"), "session_id") ==
        std::unexpected(http::Rejection{
            .status = 400,
            .body = "Invalid URL: Cannot parse `session_id` with value `%zz`: UUID parsing failed: "
                    "invalid character: found `%` at 0"}));
  CHECK(http::path_uuid(with("%FF"), "session_id") ==
        std::unexpected(
            http::Rejection{.status = 400, .body = "Invalid URL: Invalid UTF-8 in `session_id`"}));
}
