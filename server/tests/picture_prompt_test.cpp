// SPDX-License-Identifier: MIT
// The prompt of a picture: what the steward and the composer are told, what the audit row and the
// scene state keep, and what the caller gets. The expectations are those of the picture tests of
// upstream's `pipeline/stream.rs`; what comes from the code alone is marked "Derived".
#include "abort_on_drop.hpp"
#include "app_state.hpp"
#include "pipeline/image_compose.hpp"
#include "pipeline/picture_prompt.hpp"
#include "pipeline/turn.hpp"
#include "pipeline/wardrobe.hpp"
#include "routes/companion_stream.hpp"
#include "routes/views.hpp"
#include "support/filter_turn.hpp"
#include "support/repo_test.hpp"
#include "support/side_call.hpp"

#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/repo/scene_state.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace core = eros::core;
namespace pipeline = eros::server::pipeline;
using core::ActionType;
using core::Value;
using eros::llm::model_config::StyleKey;
using eros::server::AbortOnDrop;
using eros::server::routes::ImageReplyParams;
using eros::server::testing::answers;
using eros::server::testing::fails;
using eros::server::testing::kSideInstance;
using eros::server::testing::kSideSession;
using eros::server::testing::SideCall;
using eros::store::repo::scene_state::StoredOutfit;
using eros::store::testing::id;
using eros::store::testing::must;
using pipeline::DelegatedImagePrompt;
using pipeline::PictureAsk;
using pipeline::turn::TurnFacts;
using pipeline::wardrobe::AskedWear;
using Text = std::optional<std::string>;

constexpr std::string_view kComposer = R"(
[tasks.chat_companion]
model = "primary"
[tasks.chat_image_prompt_compose]
model = "composer"
)";
constexpr std::string_view kSteward = R"(
[tasks.chat_companion]
model = "primary"
[tasks.chat_image_prompt_compose]
model = "composer"
[tasks.pde_wardrobe]
model = "steward"
filter_prompt = "dress her"
)";

core::ActionPlan plan(ActionType action = ActionType::ReplyImage) {
  return {
      .action_type = action,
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

ImageReplyParams params(std::optional<StyleKey> style, Text aspect_ratio) {
  ImageReplyParams out;
  out.style = style;
  out.aspect_ratio = std::move(aspect_ratio);
  return out;
}

class Studio : public SideCall {
public:
  Studio(const std::vector<Value>& rules, std::string_view tasks) : SideCall(rules, tasks, "") {}

  PictureAsk ask(TurnFacts facts, std::string scene = "在公园") {
    return {
        .persona = persona(R"({"appearance":"freckled"})"),
        .plan = plan(),
        .image = std::nullopt,
        .scene = std::move(scene),
        .user_id = id("00000000-0000-0000-0000-0000000000c1"),
        .session_id = id(kSideSession),
        .source = pipeline::compose_source(ActionType::ReplyImage),
        .facts = std::move(facts),
    };
  }
  DelegatedImagePrompt build(PictureAsk ask) {
    return run(pipeline::build_delegated_image_prompt(state(), std::move(ask)));
  }

  // The one audit row.
  Value row() {
    CHECK(text("SELECT count(*)::text FROM engine.chat_images_events") == "1");
    return Value::parse(text("SELECT to_jsonb(e)::text FROM engine.chat_images_events e"));
  }
  Value inputs() { return row()["inputs"]; }
  // `outfit|source|wear` as the scene state holds it; empty without a row.
  std::string outfit() {
    return text("SELECT coalesce((SELECT concat_ws('|', outfit, coalesce(outfit_source, '-'), "
                "coalesce(outfit_wear, '-')) FROM engine.chat_scene_state), '')");
  }
  // What the composer read as `[此刻穿着]`.
  std::string composer_slot() {
    const auto sent = payloads_to("composer");
    REQUIRE(sent.size() == 1);
    constexpr std::string_view label = "[此刻穿着]\n";
    const auto from = sent.front().find(label) + label.size();
    return sent.front().substr(from, sent.front().find('\n', from) - from);
  }
};

StoredOutfit stored(std::string clothing, Text source, Text wear) {
  return {
      .clothing = std::move(clothing),
      .source = std::move(source),
      .wear = std::move(wear),
      .seconds_ago = 300,
  };
}

AskedWear maid() {
  return {.wear = "maid", .engine = std::nullopt, .asked = "女仆装", .fallback = "女仆装"};
}

} // namespace

TEST_CASE("picture_prompt::image_turn_style_prefers_request_then_default") {
  CHECK(pipeline::resolve_image_turn_inputs(plan(), params(StyleKey::SemiRealistic, std::nullopt))
            .style == StyleKey::SemiRealistic);
  CHECK(pipeline::resolve_image_turn_inputs(plan(), std::nullopt).style == StyleKey::Realistic);
}

TEST_CASE("picture_prompt::image_turn_aspect_prefers_plan_then_request_then_none") {
  const auto aspect = [](Text planned, const std::optional<ImageReplyParams>& image) {
    core::ActionPlan p = plan();
    p.aspect_ratio = std::move(planned);
    return pipeline::resolve_image_turn_inputs(p, image).aspect_ratio;
  };
  const ImageReplyParams wide = params(std::nullopt, "16:9");
  CHECK(aspect("3:4", wide) == Text("3:4"));
  CHECK(aspect("  ", wide) == Text("16:9"));
  CHECK(aspect(std::nullopt, std::nullopt) == std::nullopt);
  CHECK(aspect(std::nullopt, params(std::nullopt, "  ")) == std::nullopt);
}

TEST_CASE("picture_prompt::the_source_is_the_actions") {
  CHECK(pipeline::compose_source(ActionType::ReplyImage) == "chat_reply_image");
  CHECK(pipeline::compose_source(ActionType::ReplyTextImage) == "chat_reply_text_image");
  CHECK(pipeline::compose_source(ActionType::ReplyText) == "chat_reply_text_image");
}

TEST_CASE("picture_prompt::the_composer_hears_the_turns_facts", "[db]") {
  Studio studio({answers("composer", R"({"prompt":"on a rooftop","caption":"在天台"})")},
                kComposer);
  TurnFacts facts;
  facts.user_text = "拍张照";
  facts.doing = "和对方一起慢跑";
  facts.partner_gender = "男性";
  PictureAsk ask = studio.ask(std::move(facts));
  ask.image = params(StyleKey::Anime, "16:9");
  const DelegatedImagePrompt img = studio.build(std::move(ask));
  CHECK(img.subject == "on a rooftop");
  CHECK(img.caption == Text("在天台"));
  CHECK(img.aspect_ratio == Text("16:9"));
  CHECK(img.composed_prompt == std::string(eros::llm::model_config::style_preset(StyleKey::Anime)) +
                                   "\nfreckled\non a rooftop");
  CHECK(img.compose_model == Text("composer"));
  CHECK(img.compose_generation_id == Text("gen-composer"));
  CHECK(img.failures.empty());

  const auto sent = studio.payloads_to("composer");
  REQUIRE(sent.size() == 1);
  CHECK(sent.front() == "[人物外观]\nfreckled\n\n[此刻穿着]\n（无）\n\n[身体状态]\n（无）\n\n"
                        "[此刻状态]\n和对方一起慢跑\n\n[对方]\n男性\n\n[最近场景]\n在公园\n\n"
                        "[对方最新消息]\n拍张照\n\n[风格]\nanime\n\n[画幅]\n16:9");

  const Value row = studio.row();
  CHECK(row["id"] == must(img.compose_event_id).to_string());
  CHECK(row["source"] == "chat_reply_image");
  CHECK(row["status"] == "ok");
  CHECK(row["user_id"] == "00000000-0000-0000-0000-0000000000c1");
  CHECK(row["instance_id"] == kSideInstance);
  CHECK(row["session_id"] == kSideSession);
  CHECK(row["subject"] == "on a rooftop");
  CHECK(row["caption"] == "在天台");
  CHECK(row["composed_prompt"] == img.composed_prompt);
  CHECK(row["generation_id"] == "gen-composer");
  CHECK(row["attempts"] == 1);
  CHECK(row["last_failure"].is_null());
  CHECK(row["inputs"] == Value::parse(R"({
      "appearance":"freckled","clothing":"","body_state":"","current_state":"和对方一起慢跑",
      "place":"","last_place":"","partner_gender":"男性","intimacy":"","recent_scene":"在公园",
      "latest_user_msg":"拍张照","style":"anime","aspect_ratio":"16:9"})"));
  // Nothing dressed her, so her stored outfit is left as it is.
  CHECK(studio.outfit().empty());

  // Derived: the marker holds the short subject, not the whole prompt.
  const Value marker = pipeline::build_delegated_image_marker(img.marker(core::ImageRef::Previous));
  CHECK(marker == Value{{"prompt", "on a rooftop"},
                        {"image_ref", "previous"},
                        {"caption", "在天台"},
                        {"aspect_ratio", "16:9"},
                        {"compose_model", "composer"},
                        {"compose_generation_id", "gen-composer"},
                        {"compose_event_id", row["id"]}});
}

// Derived: each fact has a slot of its own, in the payload and in the row.
TEST_CASE("picture_prompt::every_fact_lands_in_its_own_slot", "[db]") {
  Studio studio({answers("composer", "SUBJECT")}, R"(
[tasks.chat_companion]
model = "primary"
[tasks.chat_image_prompt_compose]
model = "composer"
filter_prompt = ["prompt zero", "prompt one"]
)");
  TurnFacts facts;
  facts.user_text = "拍张照";
  facts.doing = "和对方一起慢跑";
  facts.body_state = "有点累";
  facts.event_lines.scene = "海边";
  facts.event_lines.last_scene = "咖啡馆";
  facts.partner_gender = "男性";
  facts.intimacy = "[亲密]\n主动的一方：角色";
  facts.torn = true;
  std::string last_section = "[刚才所在]\n咖啡馆\n\n";
  std::string last_place = "咖啡馆";
  SECTION("on any turn") {}
  // The place carried is from before the event.
  SECTION("on a turn that starts an event") {
    facts.starts_event = true;
    last_section.clear();
    last_place.clear();
  }
  PictureAsk ask = studio.ask(std::move(facts));
  ask.plan.clothing = "运动背心";
  ImageReplyParams image = params(StyleKey::Anime, "16:9");
  image.prompt_variant = "1";
  ask.image = std::move(image);
  const DelegatedImagePrompt img = studio.build(std::move(ask));

  const auto sent = studio.payloads_to("composer");
  REQUIRE(sent.size() == 1);
  CHECK(sent.front() == "[人物外观]\nfreckled\n\n[此刻穿着]\n运动背心，在战斗中被撕破了大半\n\n"
                        "[身体状态]\n有点累\n\n[此刻状态]\n和对方一起慢跑\n\n[此刻所在]\n海边\n\n" +
                            last_section +
                            "[对方]\n男性\n\n[亲密]\n主动的一方：角色\n\n[最近场景]\n在公园\n\n"
                            "[对方最新消息]\n拍张照\n\n[风格]\nanime\n\n[画幅]\n16:9");
  CHECK(studio.requests().front()["body"]["messages"][0]["content"] == "prompt one");
  CHECK(img.compose_variant == Text("1"));

  const Value row = studio.row();
  CHECK(row["variant"] == "1");
  Value inputs = Value::parse(R"({
      "appearance":"freckled","clothing":"运动背心","clothing_source":"plan",
      "body_state":"有点累","current_state":"和对方一起慢跑","place":"海边",
      "partner_gender":"男性","intimacy":"[亲密]\n主动的一方：角色","recent_scene":"在公园",
      "latest_user_msg":"拍张照","style":"anime","aspect_ratio":"16:9"})");
  inputs["last_place"] = last_place;
  CHECK(row["inputs"] == inputs);
}

// Derived: a picture that asks no steward leaves the cursor of its models where it is.
TEST_CASE("picture_prompt::a_skipped_steward_does_not_advance_its_cursor", "[db]") {
  Studio studio(
      {
          answers("steward-a", "米色开衫"),
          answers("steward-b", "白T恤"),
          answers("composer", "SUBJECT"),
      },
      R"(
[tasks.chat_companion]
model = "primary"
[tasks.chat_image_prompt_compose]
model = "composer"
[tasks.pde_wardrobe]
model = ["steward-a", "steward-b"]
filter_prompt = "dress her"
)");
  const auto asked = [&] {
    return std::pair(studio.payloads_to("steward-a").size(),
                     studio.payloads_to("steward-b").size());
  };
  using Calls = std::pair<std::size_t, std::size_t>;
  PictureAsk dressed = studio.ask({});
  dressed.plan.clothing = "运动背心";
  studio.build(std::move(dressed));
  CHECK(asked() == Calls(0, 0));
  studio.build(studio.ask({}));
  CHECK(asked() == Calls(1, 0));
  studio.build(studio.ask({}));
  CHECK(asked() == Calls(1, 1));
}

// Neither the steward nor the composer reads the scene from before the change, and both read that
// she changed.
TEST_CASE("picture_prompt::an_accepted_ask_wear_reads_nothing_from_before_the_change", "[db]") {
  Studio studio({answers("steward", "黑白女仆装"), answers("composer", "SUBJECT")}, kSteward);
  TurnFacts facts;
  facts.user_text = "换上给我看看";
  facts.asked = maid();
  studio.build(studio.ask(std::move(facts), "AI: （上一轮的亲密动作）"));
  for (const std::string_view model : {"steward", "composer"}) {
    const auto sent = studio.payloads_to(model);
    REQUIRE(sent.size() == 1);
    CAPTURE(sent.front());
    CHECK(sent.front().contains("[此刻状态]\n刚换上对方想看的这一身，正在给对方看\n\n"));
    CHECK(sent.front().contains("[最近场景]\n（无）\n\n[对方最新消息]\n"));
    CHECK(sent.front().contains("换上给我看看"));
    CHECK_FALSE(sent.front().contains("上一轮的亲密动作"));
  }
  const Value inputs = studio.inputs();
  CHECK(inputs["recent_scene"] == "");
  CHECK(inputs["current_state"] == "刚换上对方想看的这一身，正在给对方看");
  CHECK(inputs["wear"] == "maid");
  CHECK(inputs["clothing_source"] == "steward");
  CHECK(inputs["wardrobe"]["status"] == "ok");
  CHECK(inputs["wardrobe"]["asked"] == "女仆装");
  CHECK(studio.outfit() == "黑白女仆装|steward|maid");
}

// The payload says how her clothing is shown; the row and the scene state keep the clothing.
TEST_CASE("picture_prompt::a_half_undress_is_shown_and_not_stored", "[db]") {
  Studio studio({answers("steward", "黑白女仆装"), answers("composer", "SUBJECT")}, kSteward);
  TurnFacts facts;
  facts.asked = maid();
  facts.undress = core::Undress::Half;
  studio.build(studio.ask(std::move(facts)));
  CHECK(studio.composer_slot() == "黑白女仆装，解开了一半");
  CHECK(studio.inputs()["clothing"] == "黑白女仆装");
  CHECK(studio.outfit() == "黑白女仆装|steward|maid");
}

TEST_CASE("picture_prompt::the_plans_clothing_goes_before_the_steward", "[db]") {
  Studio studio({answers("steward", "米色开衫"), answers("composer", "SUBJECT")}, kSteward);
  PictureAsk ask = studio.ask({});
  SECTION("her outfit") {
    ask.plan.clothing = "运动背心";
    studio.build(ask);
    CHECK(studio.composer_slot() == "运动背心");
    const Value inputs = studio.inputs();
    CHECK(inputs["clothing_source"] == "plan");
    CHECK_FALSE(inputs.contains("wardrobe"));
    CHECK(studio.outfit() == "运动背心|plan|-");
  }
  SECTION("a blank one wins, and names no source") {
    ask.plan.clothing = " ";
    studio.build(ask);
    CHECK(studio.composer_slot() == "（无）");
    const Value inputs = studio.inputs();
    CHECK_FALSE(inputs.contains("clothing_source"));
    CHECK_FALSE(inputs.contains("wardrobe"));
    CHECK(studio.outfit().empty());
  }
  CHECK(studio.payloads_to("steward").empty());
}

TEST_CASE("picture_prompt::the_engines_clothing_leaves_the_stored_outfit", "[db]") {
  Studio studio({answers("steward", "米色开衫"), answers("composer", "SUBJECT")}, kSteward);
  TurnFacts facts;
  facts.engine_clothing = "红色连体泳衣";
  SECTION("an event's line") {
    studio.build(studio.ask(facts));
    CHECK_FALSE(studio.inputs().contains("wear"));
    CHECK(studio.outfit().empty());
  }
  // An outfit kept into the water is stored again, so that the next event can keep it.
  SECTION("an outfit she keeps") {
    facts.inherited = "swimsuit";
    studio.build(studio.ask(facts));
    CHECK(studio.inputs()["wear"] == "swimsuit");
    CHECK(studio.outfit() == "红色连体泳衣|engine|swimsuit");
  }
  CHECK(studio.inputs()["clothing_source"] == "engine");
  CHECK(studio.payloads_to("steward").empty());
}

TEST_CASE("picture_prompt::an_accepted_accessory_keeps_her_outfit_and_records_it", "[db]") {
  Studio studio({answers("steward", "白T恤"), answers("composer", "SUBJECT")}, kSteward);
  TurnFacts facts;
  SECTION("over her stored outfit") {
    facts.accessory = core::Accessory::Necklace;
    facts.before.outfit = stored("女仆装", "engine", "maid");
    studio.build(studio.ask(facts));
    CHECK(studio.payloads_to("steward").empty());
    CHECK(studio.composer_slot() == "女仆装，戴着项链");
    const Value inputs = studio.inputs();
    CHECK(inputs["clothing"] == "女仆装，戴着项链");
    CHECK(inputs["clothing_source"] == "engine");
    CHECK(inputs["wear"] == "maid");
    CHECK(inputs["accessory"] == "necklace");
    CHECK(studio.outfit() == "女仆装，戴着项链|engine|maid");
  }
  SECTION("over the steward's answer") {
    facts.accessory = core::Accessory::Lipstick;
    studio.build(studio.ask(facts));
    CHECK(studio.payloads_to("steward").front().contains("刚涂上对方想看的口红，正在给对方看"));
    CHECK(studio.composer_slot() == "白T恤，涂着口红");
    const Value inputs = studio.inputs();
    CHECK(inputs["clothing_source"] == "steward");
    CHECK(inputs["accessory"] == "lipstick");
    CHECK_FALSE(inputs.contains("wear"));
    CHECK(studio.outfit() == "白T恤，涂着口红|steward|-");
  }
}

// The steward fails, and the picture is composed all the same.
TEST_CASE("picture_prompt::the_steward_fails_open", "[db]") {
  Studio studio({fails("steward", 500), answers("composer", "SUBJECT")}, kSteward);
  TurnFacts facts;
  SECTION("nothing dresses her") {
    const DelegatedImagePrompt img = studio.build(studio.ask(facts));
    CHECK(studio.composer_slot() == "（无）");
    const Value row = studio.row();
    CHECK(row["status"] == "ok");
    CHECK(row["inputs"]["clothing"] == "");
    CHECK_FALSE(row["inputs"].contains("clothing_source"));
    CHECK(row["inputs"]["wardrobe"]["status"] == "exhausted");
    REQUIRE(row["llm_attempts"].size() == 1);
    CHECK(row["llm_attempts"][0]["task"] == "pde_wardrobe");
    REQUIRE(img.failures.size() == 1);
    CHECK(studio.outfit().empty());
  }
  // The empty slot of an accepted `favorite` is stored with its `wear`.
  SECTION("an empty asked slot is stored empty") {
    facts.asked = AskedWear{
        .wear = "favorite",
        .engine = std::nullopt,
        .asked = "她最喜欢的那身衣服",
        .fallback = std::nullopt,
    };
    studio.build(studio.ask(facts));
    CHECK(studio.outfit() == "|-|favorite");
  }
}

TEST_CASE("picture_prompt::without_an_answer_the_prompt_is_a_portrait", "[db]") {
  const std::string portrait =
      std::string(eros::llm::model_config::style_preset(StyleKey::Realistic)) + "\nfreckled";
  const auto check = [&](Studio& studio, const DelegatedImagePrompt& img) {
    CHECK(img.subject.empty());
    CHECK_FALSE(img.caption);
    CHECK_FALSE(img.compose_model);
    CHECK_FALSE(img.compose_generation_id);
    CHECK(img.composed_prompt == portrait);
    Value row = studio.row();
    CHECK(row["subject"].is_null());
    CHECK(row["caption"].is_null());
    CHECK(row["variant"].is_null());
    CHECK(row["composed_prompt"] == portrait);
    return row;
  };
  SECTION("the model answered nothing") {
    Studio studio({answers("composer", "")}, kComposer);
    const Value row = check(studio, studio.build(studio.ask({})));
    CHECK(row["status"] == "exhausted");
    CHECK(row["last_failure"] == "empty");
    CHECK(row["generation_id"] == "gen-composer");
    CHECK(row["attempts"] == 1);
    CHECK(studio.logged().contains(
        "image-compose: no subject produced this turn; falling back to a generic persona-portrait "
        "prompt (composer chain failed — see the preceding image-compose warn for the model and "
        "reason) composer_configured=true"));
  }
  // The steward's failures go before the composer's.
  SECTION("every model failed") {
    Studio studio({fails("steward", 500), fails("composer", 503)}, kSteward);
    const DelegatedImagePrompt img = studio.build(studio.ask({}));
    const Value row = check(studio, img);
    CHECK(row["generation_id"].is_null());
    CHECK(row["last_failure"] == "upstream_error");
    REQUIRE(row["llm_attempts"].size() == 2);
    CHECK(row["llm_attempts"][0]["task"] == "pde_wardrobe");
    CHECK(row["llm_attempts"][1]["task"] == "chat_image_prompt_compose");
    REQUIRE(img.failures.size() == 2);
    const auto* const first =
        std::get_if<eros::llm::failure::UpstreamAttempt>(&img.failures.front().value);
    REQUIRE(first != nullptr);
    CHECK(first->task == "pde_wardrobe");
  }
  SECTION("no composer") {
    Studio studio({}, "[tasks.chat_companion]\nmodel = \"primary\"\n");
    const Value row = check(studio, studio.build(studio.ask({})));
    CHECK(row["status"] == "not_configured");
    CHECK(row["attempts"] == 0);
    CHECK(row["last_failure"].is_null());
    CHECK(studio.requests().empty());
    CHECK(studio.logged().contains("(no [tasks.chat_image_prompt_compose] configured) "
                                   "composer_configured=false"));
  }
}

// Derived: a group's picture names its second person in both texts, and her outfit is written while
// her own session is live, not the group's.
TEST_CASE("picture_prompt::a_groups_picture", "[db]") {
  Studio studio({answers("composer", "SUBJECT")}, kComposer);
  TurnFacts facts;
  bool live = true;
  SECTION("her own session is live") {}
  SECTION("her own session is archived") {
    live = false;
    studio.sql("UPDATE engine.chat_sessions SET archived = true WHERE id = "
               "'00000000-0000-0000-0000-0000000000d2';");
  }
  facts.home_session = id("00000000-0000-0000-0000-0000000000d2");
  PictureAsk ask = studio.ask(std::move(facts));
  ask.plan.clothing = "运动背心";
  ask.source = pipeline::EVENT_SOURCE;
  ask.companion = pipeline::ImageCompanionContext{
      .name = "Bea",
      .appearance = "tall",
      .personality = std::nullopt,
      .speaker_name = "Aria",
  };
  studio.build(std::move(ask));
  CHECK(studio.payloads_to("composer")
            .front()
            .contains("[同框人物]\nBea：tall；（无）\n这张图里有两个人：Aria 和 Bea。\n\n"));
  const Value row = studio.row();
  CHECK(row["source"] == "event");
  CHECK(row["inputs"]["companion"] ==
        Value{{"name", "Bea"}, {"appearance", "tall"}, {"personality", ""}});
  CHECK(studio.outfit() == (live ? "运动背心|plan|-" : ""));
}

// The picture started beside her words. One whose task threw is built again.
TEST_CASE("picture_prompt::the_early_picture_is_joined", "[db]") {
  Studio studio({answers("composer", "SUBJECT")}, kComposer);
  bool thrown = false;
  SECTION("done") {}
  SECTION("lost") { thrown = true; }
  const auto joined = [](eros::server::AppState state, PictureAsk ask,
                         bool lost) -> asio::awaitable<DelegatedImagePrompt> {
    const auto broken = [] -> asio::awaitable<DelegatedImagePrompt> {
      throw std::runtime_error("broken");
      co_return DelegatedImagePrompt{};
    };
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto executor = co_await asio::this_coro::executor;
    AbortOnDrop<DelegatedImagePrompt> early(
        executor, lost ? broken() : pipeline::build_delegated_image_prompt(state, ask));
    co_return co_await pipeline::join_picture(&early, state, ask);
  };
  const DelegatedImagePrompt img = studio.run(joined(studio.state(), studio.ask({}), thrown));
  CHECK(img.subject == "SUBJECT");
  CHECK(studio.row()["status"] == "ok");
  CHECK(studio.logged().contains("WARN eros_engine_cpp: image-compose task failed: broken") ==
        thrown);
}
