// SPDX-License-Identifier: MIT
// The wardrobe steward: its payload, its audit, the chain of models it is asked down, how an
// accepted `ask_wear` dresses the picture, and what she keeps on into the water. The expectations
// are those of the test module of upstream's `pipeline/wardrobe.rs`, and for `dress` and the reads
// those of its picture tests in `pipeline/stream.rs`; what comes from the code alone is marked
// "Derived".
#include "pipeline/turn.hpp"
#include "pipeline/wardrobe.hpp"
#include "prompt/prompt.hpp"
#include "support/filter_turn.hpp"
#include "support/prompt_fixtures.hpp"
#include "support/repo_test.hpp"
#include "support/side_call.hpp"

#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/repo/image_events.hpp"
#include "eros/store/repo/scene_state.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {

namespace core = eros::core;
namespace failure = eros::llm::failure;
namespace turn = eros::server::pipeline::turn;
namespace wardrobe = eros::server::pipeline::wardrobe;
using core::CompanionPersona;
using core::EventKind;
using core::Value;
using core::WearStyle;
using eros::server::prompt::NowContext;
using eros::server::prompt::WaterWear;
using eros::server::prompt::Wearer;
using eros::server::testing::answers;
using eros::server::testing::fails;
using eros::server::testing::jv;
using eros::server::testing::kSideInstance;
using eros::server::testing::kSideSession;
using eros::server::testing::SideCall;
using eros::server::testing::with_art;
using eros::store::repo::image_events::LastWorn;
using eros::store::repo::scene_state::StoredOutfit;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;
using turn::TurnFacts;
using wardrobe::asked_wear;
using wardrobe::AskedWear;
using wardrobe::StewardAsk;

using Text = std::optional<std::string>;

// The payload of `payload_has_every_section_in_order`.
constexpr std::string_view kEverySection =
    "[人物外观]\nauburn hair\n\n[穿搭设定]\n平时穿白衬衫配百褶裙\n\n[衣柜]\n（无）\n\n"
    "[上次穿着]\n米色开衫（10 分钟前）\n\n[此刻状态]\n短途旅游；在坐火车\n\n"
    "[此刻时间]\n2026-11-28（周六）21:05，傍晚\n\n[最近场景]\nSCENE\n\n[对方最新消息]\nLATEST";

constexpr std::string_view kNoUnderwear = "这个世界没有人穿内衣";
constexpr std::string_view kNoOuterwear =
    "这个世界的人只穿内衣、泳装、浴袍、浴巾或性感睡衣，不穿外衣";
constexpr std::string_view kLeafClothes = "这个世界的衣服只有树叶做的";
constexpr std::string_view kNature = "她生活在大自然里：穿着耐用、方便干活，跟着天气和时令走";

// The card of `kEverySection`, with the keys of `art` laid over it.
CompanionPersona card(std::string_view art = "{}") {
  CompanionPersona p = with_art(
      R"({"appearance":"auburn hair","clothing":"平时穿白衬衫配百褶裙","timezone":"Asia/Taipei"})");
  for (const Value keys = jv(art); const auto& [key, value] : keys.items()) {
    p.genome.art_metadata[key] = value;
  }
  return p;
}

const LastWorn& cardigan() {
  static const LastWorn worn{
      .clothing = "米色开衫",
      .source = "steward",
      .wear = std::nullopt,
      .minutes = 10,
  };
  return worn;
}

const NowContext& taipei_evening() {
  static const NowContext now{.now = at("2026-11-28T13:05:00Z")};
  return now;
}

StewardAsk every_section() {
  return {
      .worn = &cardigan(),
      .current_state = "短途旅游；在坐火车",
      .now = taipei_evening(),
      .recent_scene = "SCENE",
      .latest_user_msg = "LATEST",
  };
}

StewardAsk bare_ask() {
  return {.now = taipei_evening(), .recent_scene = "S", .latest_user_msg = "L"};
}

std::string payload_for(const CompanionPersona& p) {
  return wardrobe::steward_payload(p, every_section());
}

Value audit_for(const CompanionPersona& p) {
  return wardrobe::steward_audit(p, every_section(), "ok", std::nullopt);
}

// `kEverySection` with `sections` between `[穿搭设定]` and `[衣柜]`.
std::string with_sections(std::string_view sections) {
  std::string out(kEverySection);
  out.insert(out.find("[衣柜]"), sections);
  return out;
}

bool contains(const std::string& text, std::string_view part) { return text.contains(part); }

core::ActionPlan plan() {
  return {
      .action_type = core::ActionType::ReplyText,
      .reply_style = core::ReplyStyle::Neutral,
      .affinity_deltas = core::AffinityDeltas(),
      .energy_cost = 0.0,
      .context_hints = {},
      .reply_mode = std::nullopt,
      .nudges = core::TurnNudges(),
      .clothing = std::nullopt,
      .image_caption = std::nullopt,
      .image_ref = core::ImageRef::Face,
      .aspect_ratio = std::nullopt,
      .action_response = std::nullopt,
      .refusal_free = false,
  };
}

// A persona of `wearer`, a romance-compatible pair or not, at `chemistry`, not a virgin.
WaterWear water(Wearer wearer, bool compatible, double chemistry) {
  return {
      .romance_compatible = compatible,
      .wearer = wearer,
      .virgin = false,
      .chemistry = chemistry,
      .coin = true,
  };
}

AskedWear ask(std::optional<WearStyle> style, const WaterWear& w,
              std::optional<std::string_view> name = std::nullopt) {
  return asked_wear(style, name, w, nullptr);
}

constexpr std::string_view kNoon = "2026-11-01T12:00:00Z";
constexpr std::string_view kMessage = "00000000-0000-0000-0000-0000000000e1";
// The steward is on only beside a composer.
constexpr std::string_view kTasks = R"(
[tasks.chat_image_prompt_compose]
model = "composer"
filter_prompt = "COMPOSE"
[tasks.pde_wardrobe]
model = "steward"
fallback = ["steward2"]
filter_prompt = "DRESS"
)";

std::string noon_message() {
  return std::format("INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) "
                     "VALUES ('{}', '{}', 'user', 'hi', '{}');",
                     kMessage, kSideSession, kNoon);
}

class Steward : public SideCall {
public:
  explicit Steward(const std::vector<Value>& rules) : SideCall(rules, kTasks, noon_message()) {}

  wardrobe::Dressed dress() {
    const auto config = state().model_config->resolve_wardrobe();
    TurnFacts facts;
    facts.now = NowContext{.now = at(kNoon)};
    facts.driving_message = id(kMessage);
    facts.before.outfit = StoredOutfit{
        .clothing = "米色开衫",
        .source = "steward",
        .wear = std::nullopt,
        .seconds_ago = 600,
    };
    facts.event_lines.scene = "在海边";
    facts.user_text = "hi";
    return run(wardrobe::dress(state(), must(config),
                               persona(R"({"clothing":"平时穿白衬衫配百褶裙"})"), id(kSideSession),
                               std::move(facts), "SCENE"));
  }

  // A picture of hers taken at `when`, its row's `inputs` as given.
  void picture(std::string_view when, std::string_view inputs) {
    sql(std::format("INSERT INTO engine.chat_images_events (source, user_id, instance_id, "
                    "session_id, status, inputs, attempts, created_at) VALUES ('chat_reply_image', "
                    "'00000000-0000-0000-0000-0000000000c1', '{}', '{}', 'ok', '{}', 1, '{}');",
                    kSideInstance, kSideSession, inputs, when));
  }
  std::optional<LastWorn> inherited(EventKind kind) {
    return run(wardrobe::inherited(pool(), id(kSideInstance), kind, id(kMessage)));
  }
};

} // namespace

TEST_CASE("wardrobe::payload_has_every_section_in_order") {
  CHECK(payload_for(card()) == kEverySection);
}

TEST_CASE("wardrobe::the_lucky_color_follows_the_brief") {
  const CompanionPersona with = card(R"({"lucky_color":" 红色 "})");
  CHECK(payload_for(with) == with_sections("[幸运色]\n红色\n\n"));
  CHECK(audit_for(with)["lucky_color"] == "红色");
  for (const char* const absent : {R"({"lucky_color":""})", R"({"lucky_color":7})"}) {
    const CompanionPersona p = card(absent);
    CHECK(payload_for(p) == kEverySection);
    CHECK_FALSE(audit_for(p).contains("lucky_color"));
  }
}

TEST_CASE("wardrobe::the_leanings_follow_the_lucky_color") {
  CHECK(payload_for(
            card(R"({"lucky_color":"红色","fear_cold":true,"fear_heat":true,"decorum":"love"})")) ==
        with_sections("[幸运色]\n红色\n\n[穿衣倾向]\n怕冷\n怕热\n爱体面\n\n"));
  // Without a lucky colour the section follows `[穿搭设定]`.
  CHECK(payload_for(card(R"({"fear_cold":true,"fear_heat":true,"decorum":"love"})")) ==
        with_sections("[穿衣倾向]\n怕冷\n怕热\n爱体面\n\n"));
  for (const auto& [art, line] : std::vector<std::pair<std::string_view, std::string_view>>{
           {R"({"fear_cold":true})", "怕冷"},
           {R"({"fear_heat":true})", "怕热"},
           {R"({"decorum":"love"})", "爱体面"},
           {R"({"decorum":"dislike"})", "不在乎体面"},
           {R"({"underwear":"love"})", "爱穿好看的内衣"},
           {R"({"decorum":"love","underwear":"dislike"})", "爱体面\n不爱穿内衣"},
       }) {
    INFO(art);
    CHECK(payload_for(card(art)) == with_sections(std::format("[穿衣倾向]\n{}\n\n", line)));
  }
}

TEST_CASE("wardrobe::no_leanings_no_section") {
  for (const char* const art : {
           R"({"fear_cold":false})",
           R"({"fear_cold":"yes"})",
           R"({"fear_heat":false})",
           R"({"fear_heat":1})",
           R"({"decorum":"neutral"})",
           R"({"decorum":true})",
           R"({"decorum":"Love"})",
           R"({"decorum":""})",
           R"({"decorum":null})",
           R"({"underwear":"neutral"})",
           R"({"underwear":"Love"})",
           R"({"underwear":true})",
           R"({"underwear":null})",
       }) {
    INFO(art);
    const CompanionPersona p = card(art);
    CHECK(payload_for(p) == kEverySection);
    const Value audit = audit_for(p);
    for (const char* const field : {"fear_cold", "fear_heat", "decorum", "underwear"}) {
      CHECK_FALSE(audit.contains(field));
    }
  }
}

TEST_CASE("wardrobe::the_audit_records_the_leanings_it_sent") {
  const Value all =
      audit_for(card(R"({"fear_cold":true,"fear_heat":true,"decorum":"love","underwear":"love"})"));
  CHECK(all["fear_cold"] == true);
  CHECK(all["fear_heat"] == true);
  CHECK(all["decorum"] == "love");
  CHECK(all["underwear"] == "love");
  const Value dislikes = audit_for(card(R"({"decorum":"dislike","underwear":"dislike"})"));
  CHECK(dislikes["decorum"] == "dislike");
  CHECK(dislikes["underwear"] == "dislike");
  CHECK_FALSE(dislikes.contains("fear_cold"));
  CHECK_FALSE(dislikes.contains("fear_heat"));
  const Value heat = audit_for(card(R"({"fear_heat":true})"));
  CHECK(heat["fear_heat"] == true);
  CHECK_FALSE(heat.contains("fear_cold"));
  CHECK_FALSE(heat.contains("decorum"));
}

TEST_CASE("wardrobe::the_world_rules_precede_the_wardrobe") {
  const auto both = [](std::string_view a, std::string_view b) {
    return std::format("{}；{}", a, b);
  };
  for (const auto& [setting, line] : std::vector<std::pair<std::string_view, std::string>>{
           {R"("no_underwear")", std::string(kNoUnderwear)},
           {R"("no_outerwear")", std::string(kNoOuterwear)},
           {R"("leaf_clothes")", std::string(kLeafClothes)},
           {R"("nature")", std::string(kNature)},
           {R"("steppe")", std::string(kNature)},
           {R"("seaside")", std::string(kNature)},
           {R"("remote_island")", std::string(kNature)},
           {R"("wild_west")", std::string(kNature)},
           {R"("drowned_world")", std::string(kNature)},
           {R"("frozen")", std::string(kNature)},
           // A member without a line adds nothing, in either order.
           {R"(["modern","frozen"])", std::string(kNature)},
           {R"(["seaside","fantasy"])", std::string(kNature)},
           {R"(["dream","no_underwear","artists"])", std::string(kNoUnderwear)},
           // Two joined, in the card's order.
           {R"(["no_underwear","leaf_clothes"])", both(kNoUnderwear, kLeafClothes)},
           {R"(["leaf_clothes","no_underwear"])", both(kLeafClothes, kNoUnderwear)},
           {R"(["seaside","no_outerwear"])", both(kNature, kNoOuterwear)},
           {R"(["no_outerwear","fantasy","seaside"])", both(kNoOuterwear, kNature)},
           // Two nature places say the line once.
           {R"(["nature","steppe"])", std::string(kNature)},
       }) {
    INFO(setting);
    const CompanionPersona p = card(std::format(R"({{"setting":{}}})", setting));
    CHECK(payload_for(p) == with_sections(std::format("[世界规则]\n{}\n\n", line)));
    CHECK(audit_for(p)["world_rules"] == line);
  }
  // After `[幸运色]` and `[穿衣倾向]` when the card has them.
  CHECK(payload_for(card(R"({"setting":["no_outerwear","nature"],"lucky_color":"红色",
                             "fear_cold":true,"underwear":"love"})")) ==
        with_sections(std::format(
            "[幸运色]\n红色\n\n[穿衣倾向]\n怕冷\n爱穿好看的内衣\n\n[世界规则]\n{}；{}\n\n",
            kNoOuterwear, kNature)));
}

TEST_CASE("wardrobe::no_world_line_no_section") {
  for (const char* const setting : {
           R"("modern")",
           R"("fantasy")",
           R"("cyberpunk")",
           R"("space")",
           R"("no_toilets")",
           R"("atlantis")",
           R"("no_firearms")",
           R"("always_raining")",
           R"("artists")",
           R"("agrarian")",
           R"(["modern","fantasy","artists"])",
           R"(["shang","fantasy","no_firearms"])",
           "7",
       }) {
    INFO(setting);
    const CompanionPersona p = card(std::format(R"({{"setting":{}}})", setting));
    CHECK(payload_for(p) == kEverySection);
    CHECK_FALSE(audit_for(p).contains("world_rules"));
  }
  CHECK_FALSE(audit_for(card()).contains("world_rules"));
}

TEST_CASE("wardrobe::the_underwear_key_is_silent_in_no_underwear") {
  for (const char* const setting :
       {R"("no_underwear")", R"(["modern","no_underwear"])", R"(["no_underwear","seaside"])"}) {
    INFO(setting);
    const std::string plain = payload_for(card(std::format(R"({{"setting":{}}})", setting)));
    for (const char* const taste : {"love", "dislike"}) {
      const CompanionPersona p =
          card(std::format(R"({{"setting":{},"underwear":"{}"}})", setting, taste));
      CHECK(payload_for(p) == plain);
      CHECK_FALSE(audit_for(p).contains("underwear"));
      // The other leanings stay.
      const CompanionPersona more =
          card(std::format(R"({{"setting":{},"underwear":"{}","fear_cold":true,"decorum":"love"}})",
                           setting, taste));
      CHECK(contains(payload_for(more), "[穿衣倾向]\n怕冷\n爱体面\n\n[世界规则]"));
      CHECK_FALSE(audit_for(more).contains("underwear"));
    }
  }
  for (const char* const setting : {"no_outerwear", "leaf_clothes", "nature", "modern"}) {
    INFO(setting);
    const CompanionPersona p =
        card(std::format(R"({{"setting":"{}","underwear":"dislike"}})", setting));
    CHECK(contains(payload_for(p), "[穿衣倾向]\n不爱穿内衣\n\n"));
    CHECK(audit_for(p)["underwear"] == "dislike");
  }
}

TEST_CASE("wardrobe::unclothed_still_bypasses_the_steward") {
  const auto facts = [](std::string_view setting) {
    TurnFacts f;
    f.engine_clothing =
        eros::server::prompt::world_clothing(card(std::format(R"({{"setting":{}}})", setting)));
    return f;
  };
  for (const char* const setting : {
           R"("unclothed")",
           R"(["unclothed","no_underwear"])",
           R"(["no_outerwear","unclothed"])",
           R"(["leaf_clothes","unclothed","fantasy"])",
           R"(["seaside","unclothed"])",
       }) {
    INFO(setting);
    const TurnFacts f = facts(setting);
    CHECK(f.engine_clothing == Text(eros::server::prompt::NOTHING_ON));
    CHECK_FALSE(f.needs_steward(plan()));
  }
  for (const char* const setting : {
           R"("no_underwear")",
           R"("no_outerwear")",
           R"("leaf_clothes")",
           R"("nature")",
           R"(["no_underwear","leaf_clothes"])",
           R"(["seaside","no_outerwear"])",
       }) {
    INFO(setting);
    const TurnFacts f = facts(setting);
    CHECK_FALSE(f.engine_clothing);
    CHECK(f.needs_steward(plan()));
  }
}

TEST_CASE("wardrobe::steward_payload_places_the_scene_after_the_state") {
  const CompanionPersona p = card();
  StewardAsk asks = every_section();
  asks.place = "在山顶";
  std::string with = wardrobe::steward_payload(p, asks);
  constexpr std::string_view kPlace = "[此刻所在]\n在山顶\n\n";
  CHECK(contains(with, "[此刻状态]\n短途旅游；在坐火车\n\n[此刻所在]\n在山顶\n\n[此刻时间]"));
  with.erase(with.find(kPlace), kPlace.size());
  CHECK(with == kEverySection);
  asks.current_state = std::nullopt;
  CHECK(contains(wardrobe::steward_payload(p, asks),
                 "[上次穿着]\n米色开衫（10 分钟前）\n\n[此刻所在]\n在山顶\n\n[此刻时间]"));
  StewardAsk blank = every_section();
  blank.place = "  ";
  CHECK(wardrobe::steward_payload(p, blank) == kEverySection);
}

TEST_CASE("wardrobe::the_steward_reads_the_carried_place") {
  StewardAsk asks = bare_ask();
  asks.current_state = "慢跑";
  asks.last_place = "在地铁上";
  CHECK(contains(wardrobe::steward_payload(with_art("{}"), asks),
                 "[此刻状态]\n慢跑\n\n[刚才所在]\n在地铁上\n\n[此刻时间]"));
}

TEST_CASE("wardrobe::payload_writes_none_for_empty_sections_and_drops_the_state") {
  StewardAsk asks = bare_ask();
  asks.recent_scene = "  ";
  asks.latest_user_msg = "";
  const std::string s = wardrobe::steward_payload(with_art("{}"), asks);
  for (const char* const label :
       {"人物外观", "穿搭设定", "衣柜", "上次穿着", "最近场景", "对方最新消息"}) {
    INFO(label);
    CHECK(contains(s, std::format("[{}]\n（无）", label)));
  }
  CHECK_FALSE(contains(s, "[此刻状态]"));
  CHECK(contains(wardrobe::steward_payload(with_art(R"({"clothing":["a","b"]})"), bare_ask()),
                 "[穿搭设定]\n（无）"));
}

TEST_CASE("wardrobe::payload_lists_her_clothing_items") {
  CompanionPersona p = with_art("{}");
  p.items = {
      {.kind = core::ItemKind::Clothing, .name = "红色旗袍", .gifted = true},
      {.kind = core::ItemKind::Item, .name = "吉他", .gifted = false},
  };
  CHECK(contains(wardrobe::steward_payload(p, bare_ask()), "[衣柜]\n「红色旗袍」（对方送的）\n\n"));
}

TEST_CASE("wardrobe::audit_holds_the_sections_as_sent") {
  CompanionPersona p = with_art(R"({"clothing":" 只穿裙子 ","timezone":"Asia/Taipei"})");
  p.items = {{.kind = core::ItemKind::Clothing, .name = "白色开衫", .gifted = false}};
  const LastWorn worn{
      .clothing = "毛衣",
      .source = std::nullopt,
      .wear = std::nullopt,
      .minutes = 10,
  };
  StewardAsk asks = bare_ask();
  asks.worn = &worn;
  const Value audit = wardrobe::steward_audit(p, asks, "ok", "gen_1");
  CHECK(audit == jv(R"({
      "status":"ok","generation_id":"gen_1","brief":"只穿裙子","items":"「白色开衫」",
      "last_worn":"毛衣（10 分钟前）","now":"2026-11-28（周六）21:05，傍晚"})"));
  const std::string s = wardrobe::steward_payload(p, asks);
  for (const auto& [label, key] : std::vector<std::pair<std::string_view, std::string_view>>{
           {"穿搭设定", "brief"},
           {"衣柜", "items"},
           {"上次穿着", "last_worn"},
           {"此刻时间", "now"},
       }) {
    INFO(label);
    CHECK(contains(s, std::format("[{}]\n{}\n\n", label, audit[key].get<std::string>())));
  }
}

TEST_CASE("wardrobe::audit_writes_the_empty_string_for_none") {
  const Value audit =
      wardrobe::steward_audit(with_art("{}"), bare_ask(), "exhausted", std::nullopt);
  CHECK(audit["status"] == "exhausted");
  CHECK_FALSE(audit.contains("generation_id"));
  CHECK_FALSE(audit.contains("asked"));
  for (const char* const key : {"brief", "items", "last_worn"}) {
    CHECK(audit[key] == "");
  }
}

TEST_CASE("wardrobe::a_last_picture_with_an_empty_slot_reads_as_none") {
  const LastWorn worn{.clothing = "", .source = std::nullopt, .wear = "favorite", .minutes = 10};
  StewardAsk asks = bare_ask();
  asks.worn = &worn;
  CHECK(contains(wardrobe::steward_payload(with_art("{}"), asks), "[上次穿着]\n（无）\n\n"));
  CHECK(wardrobe::steward_audit(with_art("{}"), asks, "ok", std::nullopt)["last_worn"] == "");
}

TEST_CASE("wardrobe::the_ask_follows_the_last_picture") {
  StewardAsk asks = bare_ask();
  asks.asked = "女仆装";
  CHECK(contains(wardrobe::steward_payload(with_art("{}"), asks),
                 "[上次穿着]\n（无）\n\n[对方想让她换上]\n女仆装\n\n"));
  CHECK(wardrobe::steward_audit(with_art("{}"), asks, "ok", std::nullopt)["asked"] == "女仆装");
}

TEST_CASE("wardrobe::an_asked_for_towel_is_off_the_sauna_ladder_and_a_yukata_is_its_words") {
  for (const double chemistry : {0.0, 0.2, 0.5, 0.97}) {
    CHECK(ask(WearStyle::Towel, water(Wearer::Female, true, chemistry)).engine ==
          Text("身上只松松地裹着一条浴巾"));
    CHECK(ask(WearStyle::Towel, water(Wearer::Female, false, chemistry)).engine ==
          Text("身上只裹着一条浴巾"));
  }
  CHECK(ask(WearStyle::Yukata, water(Wearer::Female, true, 0.5)) ==
        AskedWear{
            .wear = "yukata", .engine = std::nullopt, .asked = "日式浴衣", .fallback = "日式浴衣"});
}

TEST_CASE("wardrobe::asked_wear_by_style") {
  const WaterWear her = water(Wearer::Female, true, 0.97);
  const auto drawn = [](std::string_view wear, std::string line, std::string words) {
    return AskedWear{.wear = wear, .engine = line, .asked = std::move(words), .fallback = line};
  };
  const auto worded = [](std::string_view wear, std::string words) {
    return AskedWear{.wear = wear, .engine = std::nullopt, .asked = words, .fallback = words};
  };
  const auto open = [](std::string_view wear, std::string words) {
    return AskedWear{
        .wear = wear,
        .engine = std::nullopt,
        .asked = std::move(words),
        .fallback = std::nullopt,
    };
  };

  // A swimsuit: the ladder without its naked rung.
  CHECK(ask(WearStyle::Swimsuit, her) == drawn("swimsuit", "String bikini", "泳衣"));
  CHECK(ask(WearStyle::Swimsuit, water(Wearer::Male, true, 0.97)).engine == Text("swim briefs"));
  CHECK(ask(WearStyle::Swimsuit, water(Wearer::Female, false, 0.97)).engine ==
        Text("plain one-piece swimsuit"));
  // A gender the ladder does not dress: the steward's, else 泳衣.
  CHECK(ask(WearStyle::Swimsuit, water(Wearer::Other, true, 0.97)) == worded("swimsuit", "泳衣"));

  CHECK(ask(WearStyle::Towel, her) == drawn("towel", "身上只松松地裹着一条浴巾", "浴巾"));
  CHECK(ask(WearStyle::Towel, water(Wearer::Female, false, 0.97)) ==
        drawn("towel", "身上只裹着一条浴巾", "浴巾"));

  // A few leaves: the engine's line for any pair.
  for (const bool compatible : {true, false}) {
    const AskedWear leaf = ask(WearStyle::Leaf, water(Wearer::Female, compatible, 0.97));
    CHECK(leaf.engine == Text("身上只用几片树叶遮着"));
    CHECK(leaf.fallback == leaf.engine);
    CHECK(leaf.wear == "leaf");
  }

  CHECK(ask(WearStyle::Maid, her) == worded("maid", "女仆装"));
  // `favorite` names no garment: the steward's, else the judge's.
  CHECK(ask(WearStyle::Favorite, her) == open("favorite", "她最喜欢的那身衣服"));
  CHECK(ask(std::nullopt, her) == open("none", "她自己挑的一身"));
  CHECK(ask(WearStyle::Custom, her, "白衬衫配百褶裙") == worded("custom", "「白衬衫配百褶裙」"));
  // A custom without a name reads as an ask without a style.
  CHECK(ask(WearStyle::Custom, her) == open("custom", "她自己挑的一身"));

  std::size_t plain = 0;
  for (const WearStyle style : core::WearStyle_ALL) {
    if (style == WearStyle::Swimsuit || style == WearStyle::Towel || style == WearStyle::Leaf ||
        style == WearStyle::Topless || style == WearStyle::Favorite || style == WearStyle::Custom) {
      continue;
    }
    INFO(core::as_str(style));
    const auto words = core::zh(style);
    CHECK(ask(style, her) == worded(core::as_str(style), std::string(must(words))));
    ++plain;
  }
  CHECK(plain == 33);
}

TEST_CASE("wardrobe::topless_over_the_last_picture") {
  const auto last = [](std::string clothing, std::string wear) {
    return LastWorn{
        .clothing = std::move(clothing),
        .source = "engine",
        .wear = std::move(wear),
        .minutes = 10,
    };
  };
  const std::string wrapped = "上身什么都没穿，下半身还是原来的：女仆装";
  const LastWorn maid = last("女仆装", "maid");
  const LastWorn topless = last(wrapped, "topless");
  const LastWorn unnamed = last("", "favorite");
  for (const Wearer wearer : {Wearer::Female, Wearer::Male, Wearer::Other}) {
    const auto over = [&](const LastWorn* worn) {
      const AskedWear a =
          asked_wear(WearStyle::Topless, std::nullopt, water(wearer, true, 0.97), worn);
      CHECK(a.engine == std::nullopt);
      CHECK(a.wear == "topless");
      CHECK(a.asked == "上空：上身什么都不穿，下半身保持 [上次穿着] 的样子");
      return a.fallback;
    };
    CHECK(over(nullptr) == Text("上身什么都没穿"));
    CHECK(over(&maid) == Text(wrapped));
    CHECK(over(&topless) == Text(wrapped));
    CHECK(over(&unnamed) == Text("上身什么都没穿"));
  }
}

TEST_CASE("wardrobe::an_outfit_is_kept_into_every_wet_kind_but_naturism") {
  for (const auto& [kind, kept] : std::vector<std::pair<EventKind, bool>>{
           {EventKind::SwimmingTogether, true},
           {EventKind::ScubaDivingTogether, true},
           {EventKind::SurfingTogether, true},
           {EventKind::WindsurfingTogether, true},
           {EventKind::HotSpringTogether, true},
           {EventKind::SaunaTogether, true},
           {EventKind::SunbathingTogether, true},
           {EventKind::SkinnyDippingTogether, false},
           {EventKind::FreeDivingTogether, false},
           {EventKind::JoggingTogether, false},
       }) {
    INFO(core::as_str(kind));
    CHECK(wardrobe::keeps_into_the_water(kind) == kept);
  }
}

TEST_CASE("wardrobe::the_steward_dresses_her", "[db]") {
  Steward turn({answers("steward", " 白色连衣裙 ")});
  const auto dressed = turn.dress();
  CHECK(dressed.clothing == Text("白色连衣裙"));
  CHECK(dressed.failures.empty());
  CHECK(dressed.audit == jv(R"({
      "status":"ok","generation_id":"gen-steward","brief":"平时穿白衬衫配百褶裙","items":"",
      "last_worn":"米色开衫（10 分钟前）","now":"2026-11-01（周日）20:00，傍晚"})"));
  const auto sent = turn.payloads_to("steward");
  REQUIRE(sent.size() == 1);
  CHECK(sent.front() ==
        "[人物外观]\n（无）\n\n[穿搭设定]\n平时穿白衬衫配百褶裙\n\n[衣柜]\n（无）\n\n[上次穿着]\n"
        "米色开衫（10 分钟前）\n\n[此刻所在]\n在海边\n\n[此刻时间]\n2026-11-01（周日）20:00，傍晚"
        "\n\n[最近场景]\nSCENE\n\n[对方最新消息]\nhi");
  CHECK(turn.requests().front()["body"]["messages"][0]["content"] == "DRESS");
  CHECK(turn.text("SELECT string_agg(concat_ws('|', task, generation_id), ' ') FROM "
                  "engine.llm_generations") == "pde_wardrobe|gen-steward");
}

TEST_CASE("wardrobe::a_blank_answer_moves_on", "[db]") {
  Steward turn({answers("steward", "  "), answers("steward2", "毛衣")});
  const auto dressed = turn.dress();
  CHECK(dressed.clothing == Text("毛衣"));
  CHECK(dressed.failures.empty());
  CHECK(dressed.audit["status"] == "ok");
  CHECK(dressed.audit["generation_id"] == "gen-steward2");
}

TEST_CASE("wardrobe::a_chain_without_an_answer_is_exhausted", "[db]") {
  Steward turn({fails("steward", 500), fails("steward2", 500)});
  const auto dressed = turn.dress();
  CHECK_FALSE(dressed.clothing);
  CHECK(dressed.audit["status"] == "exhausted");
  CHECK_FALSE(dressed.audit.contains("generation_id"));
  std::vector<std::string> failed;
  for (const failure::AttemptFailure& attempt : dressed.failures) {
    const auto* const upstream = std::get_if<failure::UpstreamAttempt>(&attempt.value);
    REQUIRE(upstream != nullptr);
    CHECK(upstream->http_status == 500);
    failed.push_back(std::format("{} {}", upstream->task, upstream->model));
  }
  CHECK(failed == std::vector<std::string>{"pde_wardrobe steward", "pde_wardrobe steward2"});
}

// An answer is one line of at most 200 characters that cannot open a section of its own.
TEST_CASE("wardrobe::the_answer_is_sanitised", "[db]") {
  std::string long_answer = "[最近场景]\n";
  std::string kept;
  for (int i = 0; i < 300; ++i) {
    long_answer += "裙";
    if (i < 200) {
      kept += "裙";
    }
  }
  Steward turn({answers("steward", long_answer)});
  CHECK(turn.dress().clothing == Text(kept));
}

TEST_CASE("wardrobe::last_worn_reads_the_window_before_the_moment", "[db]") {
  Steward turn({});
  const auto read = [&](std::optional<std::string_view> message,
                        std::optional<std::string_view> now) {
    return turn.run(wardrobe::last_worn(turn.pool(), id(kSideInstance),
                                        message ? std::optional(id(*message)) : std::nullopt,
                                        now ? std::optional(at(*now)) : std::nullopt));
  };
  CHECK_FALSE(read(kMessage, std::nullopt));
  turn.picture("2026-11-01T11:50:00Z",
               R"({"clothing":"毛衣","clothing_source":"steward","wear":"casual"})");
  const LastWorn sweater{.clothing = "毛衣", .source = "steward", .wear = "casual", .minutes = 10};
  CHECK(read(kMessage, std::nullopt) == sweater);
  CHECK(read(std::nullopt, kNoon) == sweater);
  CHECK_FALSE(read(std::nullopt, std::nullopt));
  // Derived: one minute past the window is no last picture.
  CHECK_FALSE(read(std::nullopt, "2026-11-01T14:51:00Z"));
}

// What she changed into before the message that placed the event is kept through it, when its style
// goes into that water.
TEST_CASE("wardrobe::inherited_keeps_a_style_that_goes_into_the_water", "[db]") {
  Steward turn({});
  turn.picture("2026-11-01T11:50:00Z",
               R"({"clothing":"红色泳衣","clothing_source":"steward","wear":"swimsuit"})");
  // A picture after the placing message is not what she came in.
  turn.picture("2026-11-01T12:05:00Z",
               R"({"clothing":"毛衣","clothing_source":"steward","wear":"casual"})");
  const auto kept = turn.inherited(EventKind::SwimmingTogether);
  CHECK(must(kept).clothing == "红色泳衣");
  CHECK_FALSE(turn.inherited(EventKind::SkinnyDippingTogether));
  CHECK_FALSE(turn.inherited(EventKind::JoggingTogether));

  for (const char* const inputs : {
           R"({"clothing":"","wear":"swimsuit"})",
           R"({"clothing":"红色泳衣"})",
           R"({"clothing":"红色泳衣","wear":"none"})",
           R"({"clothing":"大衣","wear":"winter"})",
       }) {
    INFO(inputs);
    turn.sql("DELETE FROM engine.chat_images_events;");
    turn.picture("2026-11-01T11:50:00Z", inputs);
    CHECK_FALSE(turn.inherited(EventKind::SwimmingTogether));
  }
}
