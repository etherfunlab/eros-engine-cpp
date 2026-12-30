// SPDX-License-Identifier: MIT
// The judge of a turn: how its verdict is read, what it may do, what it is told, and what its
// audit row keeps.
#include "pipeline/judge.hpp"
#include "pipeline/reasoning_call.hpp"
#include "pipeline/transcript.hpp"
#include "support/app_test.hpp"
#include "support/decision_input.hpp"
#include "support/fake_provider.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/pde.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <format>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace core = eros::core;
namespace pipeline = eros::server::pipeline;
using core::ActionType;
using core::NeedLevel;
using core::Needs;
using core::UserAction;
using core::Value;
using eros::llm::model_config::ModelConfig;
using eros::server::testing::decision_input;
using eros::server::testing::judge_persona;
using eros::server::testing::make_affinity;
using eros::server::testing::message_of;
using eros::server::testing::pos;
using eros::server::testing::run_until_done;
using pipeline::JudgeTranscript;
using pipeline::parse_pde_verdict;
using pipeline::PdeAction;
using pipeline::PdeCtxExtras;
using pipeline::PdeStatus;

std::string ctx_of(const core::DecisionInput& input, const PdeCtxExtras& extras = {}) {
  return pipeline::build_pde_ctx(JudgeTranscript{}, input, extras);
}

core::ConversationSignals signals(std::int64_t messages, std::optional<double> since_ghost) {
  return {.message_count = messages,
          .hours_since_last_message = 1.0,
          .ghost_streak = 0,
          .hours_since_last_ghost = since_ghost};
}

pipeline::PdeDecisionRun run_of(std::optional<pipeline::PdeVerdict> verdict,
                                std::optional<std::string> raw, std::string reasoning) {
  pipeline::PdeDecisionRun run;
  run.verdict = std::move(verdict);
  run.raw = std::move(raw);
  run.reasoning = std::move(reasoning);
  return run;
}

// The text of a payload of `answer`'s verdict.
std::string payload(std::string_view answer, std::string reasoning = "",
                    std::optional<core::ReplyMode> mode = std::nullopt,
                    std::optional<core::TurnNudges> nudges = std::nullopt) {
  const auto out = pipeline::pde_audit_payload(
      run_of(parse_pde_verdict(answer).value(), std::nullopt, std::move(reasoning)), mode, nudges);
  return core::json::value_text(out.value());
}

} // namespace

TEST_CASE("judge::a_whole_verdict") {
  const auto v = parse_pde_verdict(
      R"({"action":"reply_text_image","inner_state":"有点想他","reply_mode":"ask","reason":"why",
          "image_ref":"previous","aspect_ratio":"3:4","clothing":"睡裙","action_response":"refuse",
          "needs":{"social":"low","emotional":"high","outing":"mid","indulgence":null},"more":1})");
  REQUIRE(v);
  CHECK(*v == pipeline::PdeVerdict{
                  .action = PdeAction::ReplyTextImage,
                  .inner_state = "有点想他",
                  .reply_mode = core::ReplyMode::Ask,
                  .reason = "why",
                  .image_ref = core::ImageRef::Previous,
                  .aspect_ratio = "3:4",
                  .clothing = "睡裙",
                  .action_response = core::ActionResponse::Refuse,
                  .needs = pipeline::VerdictNeeds{.social = NeedLevel::Low,
                                                  .emotional = NeedLevel::High,
                                                  .outing = NeedLevel::Mid,
                                                  .indulgence = std::nullopt},
              });
}

TEST_CASE("judge::only_the_action_is_required") {
  const auto v = parse_pde_verdict(R"({"action":"ghost"})");
  REQUIRE(v);
  CHECK(*v == pipeline::PdeVerdict{.action = PdeAction::Ghost,
                                   .inner_state = "",
                                   .reply_mode = std::nullopt,
                                   .reason = std::nullopt,
                                   .image_ref = core::ImageRef::Face,
                                   .aspect_ratio = std::nullopt,
                                   .clothing = std::nullopt,
                                   .action_response = std::nullopt,
                                   .needs = std::nullopt});
  // As a strict provider answers.
  CHECK(parse_pde_verdict(
            R"({"action":"ghost","inner_state":"","reply_mode":null,"reason":null,
                "image_ref":"face","aspect_ratio":null,"clothing":null,"action_response":null,
                "needs":null})") == v);
  CHECK_FALSE(parse_pde_verdict(R"({"inner_state":"x"})"));
}

TEST_CASE("judge::a_verdict_in_a_fence_or_prose") {
  for (const std::string_view text :
       {"```json\n{\"action\":\"reply_text\",\"inner_state\":\"a } b\"}\n```",
        "Sure: {\"action\":\"reply_text\",\"inner_state\":\"a } b\"} — done."}) {
    const auto v = parse_pde_verdict(text);
    REQUIRE(v);
    CHECK(v->action == PdeAction::ReplyText);
    CHECK(v->inner_state == "a } b");
  }
  CHECK_FALSE(parse_pde_verdict("reply_text"));
  CHECK_FALSE(parse_pde_verdict(""));
  CHECK_FALSE(parse_pde_verdict(R"({"action":"reply_text")"));
}

// serde reads a struct from the array of its fields too; around an object, an array is prose.
TEST_CASE("judge::a_verdict_in_an_array") {
  const auto v = parse_pde_verdict(R"(["reply_image","想","listen"])");
  REQUIRE(v);
  CHECK(v->action == PdeAction::ReplyImage);
  CHECK(v->inner_state == "想");
  CHECK(v->reply_mode == core::ReplyMode::Listen);
  CHECK(v->needs == std::nullopt);
  const auto wrapped = parse_pde_verdict(R"([{"action":"product_qa"}])");
  REQUIRE(wrapped);
  CHECK(wrapped->action == PdeAction::ProductQa);
  CHECK_FALSE(parse_pde_verdict("[]"));
}

TEST_CASE("judge::a_field_of_a_wrong_type_refuses_the_verdict") {
  for (const std::string_view text : {
           R"({"action":"dance"})",
           R"({"action":null})",
           R"({"action":"reply_text","inner_state":null})",
           R"({"action":"reply_text","inner_state":7})",
           R"({"action":"reply_text","reply_mode":"maybe"})",
           R"({"action":"reply_text","reason":["x"]})",
           R"({"action":"reply_text","image_ref":null})",
           R"({"action":"reply_text","image_ref":"body"})",
           R"({"action":"reply_text","aspect_ratio":1})",
           R"({"action":"reply_text","clothing":{}})",
           R"({"action":"reply_text","action_response":"yes"})",
           R"({"action":"reply_text","action":"ghost"})",
       }) {
    INFO(text);
    CHECK_FALSE(parse_pde_verdict(text));
  }
}

TEST_CASE("judge::bad_needs_keep_the_verdict") {
  for (const std::string_view needs :
       {"null", R"({"social":"medium","emotional":"mid"})", R"({"hunger":"high"})", R"("hungry")",
        R"({"social":"low","emotional":"mid","outing":5})", "3", "[]", R"(["low"])",
        R"(["low","mid","high","mid","low"])"}) {
    INFO(needs);
    const auto v = parse_pde_verdict(std::format(R"({{"action":"ghost","needs":{}}})", needs));
    REQUIRE(v);
    CHECK(v->action == PdeAction::Ghost);
    CHECK(v->needs == std::nullopt);
  }
  // Keys of older prompts are ignored, and a sequence is a struct.
  for (const std::string_view needs :
       {R"({"hunger":"high","social":"low","stamina":"mid","emotional":"mid"})",
        R"(["low","mid"])"}) {
    INFO(needs);
    const auto v = parse_pde_verdict(std::format(R"({{"action":"ghost","needs":{}}})", needs));
    REQUIRE(v);
    CHECK(v->needs == pipeline::VerdictNeeds{.social = NeedLevel::Low,
                                             .emotional = NeedLevel::Mid,
                                             .outing = std::nullopt,
                                             .indulgence = std::nullopt});
  }
}

TEST_CASE("judge::a_need_left_out_keeps_the_level_shown") {
  const pipeline::VerdictNeeds rated{.social = NeedLevel::High,
                                     .emotional = NeedLevel::Mid,
                                     .outing = std::nullopt,
                                     .indulgence = NeedLevel::Low};
  const Needs shown{.social = NeedLevel::Low,
                    .emotional = NeedLevel::Low,
                    .outing = NeedLevel::High,
                    .indulgence = NeedLevel::High};
  CHECK(rated.resolve(shown) == Needs{.social = NeedLevel::High,
                                      .emotional = NeedLevel::Mid,
                                      .outing = NeedLevel::High,
                                      .indulgence = NeedLevel::Low});
  CHECK(rated.resolve(std::nullopt).outing == NeedLevel::Mid);
}

TEST_CASE("judge::the_response_format_is_strict_over_every_field") {
  const Value format = pipeline::pde_response_format();
  CHECK(format["type"] == "json_schema");
  CHECK(format["json_schema"]["name"] == "pde_verdict");
  CHECK(format["json_schema"]["strict"] == true);
  const Value& schema = format["json_schema"]["schema"];
  CHECK(schema["additionalProperties"] == false);
  CHECK(schema["required"].size() == schema["properties"].size());
  for (const Value& key : schema["required"]) {
    CHECK(schema["properties"].contains(key.get<std::string>()));
  }
  CHECK(schema["properties"]["action_response"] ==
        Value::parse(R"({"type":["string","null"],"enum":["accept","refuse",null]})"));
  CHECK(schema["properties"]["needs"] == Value::parse(R"({"type":["object","null"],
      "additionalProperties":false,"required":["social","emotional","outing","indulgence"],
      "properties":{"social":{"type":"string","enum":["low","mid","high"]},
        "emotional":{"type":"string","enum":["low","mid","high"]},
        "outing":{"type":"string","enum":["low","mid","high"]},
        "indulgence":{"type":"string","enum":["low","mid","high"]}}})"));
}

TEST_CASE("judge::a_picture_needs_an_executor_and_a_composer") {
  const ModelConfig without =
      ModelConfig::from_toml_str("[tasks.chat_companion]\nmodel = \"m\"\n").value();
  const ModelConfig with = ModelConfig::from_toml_str("[tasks.chat_image_prompt_compose]\nmodel = "
                                                      "\"m\"\nfilter_prompt = { a = \"X\" }\n")
                               .value();
  CHECK_FALSE(pipeline::image_capability_available(true, without));
  CHECK(pipeline::image_capability_available(true, with));
  CHECK_FALSE(pipeline::image_capability_available(false, with));
}

TEST_CASE("judge::the_guard_degrades_and_honours") {
  const core::Affinity affinity = decision_input().affinity;
  const auto acted = [&affinity](PdeAction proposed, const core::ConversationSignals& s, bool image,
                                 bool product_qa, bool action_turn) {
    return pipeline::guard_action(proposed, affinity, s, image, product_qa, action_turn);
  };
  const auto calm = signals(50, 5.0);
  CHECK(acted(PdeAction::Ghost, calm, false, false, false) == ActionType::Ghost);
  CHECK(acted(PdeAction::Ghost, signals(3, std::nullopt), false, false, false) ==
        ActionType::ReplyText);
  CHECK(acted(PdeAction::ReplyText, calm, true, true, false) == ActionType::ReplyText);
  CHECK(acted(PdeAction::ReplyImage, calm, true, false, false) == ActionType::ReplyImage);
  CHECK(acted(PdeAction::ReplyImage, calm, false, false, false) == ActionType::ReplyText);
  CHECK(acted(PdeAction::ReplyTextImage, calm, true, false, false) == ActionType::ReplyTextImage);
  CHECK(acted(PdeAction::ReplyTextImage, calm, false, false, false) == ActionType::ReplyText);
  CHECK(acted(PdeAction::ProductQa, calm, false, true, false) == ActionType::ProductQa);
  CHECK(acted(PdeAction::ProductQa, calm, false, false, false) == ActionType::ReplyText);
  // An action is answered in character; a picture is still hers to send.
  CHECK(acted(PdeAction::Ghost, calm, true, true, true) == ActionType::ReplyText);
  CHECK(acted(PdeAction::ProductQa, calm, true, true, true) == ActionType::ReplyText);
  CHECK(acted(PdeAction::ReplyTextImage, calm, true, true, true) == ActionType::ReplyTextImage);
}

TEST_CASE("judge::the_ghosting_killswitch_keeps_the_mood") {
  const core::DecisionInput input = decision_input();
  const auto plan = [&input](ActionType type) {
    return core::plan_for(input, type, {}, std::nullopt, std::nullopt, core::ImageRef::Face,
                          std::nullopt, std::nullopt);
  };
  const std::vector<std::string> hints{"想躲"};
  CHECK(pipeline::apply_ghosting_killswitch(plan(ActionType::Ghost), true, input, hints)
            .action_type == ActionType::Ghost);
  const auto down =
      pipeline::apply_ghosting_killswitch(plan(ActionType::Ghost), false, input, hints);
  CHECK(down.action_type == ActionType::ReplyText);
  CHECK(down.context_hints == hints);
  CHECK(pipeline::apply_ghosting_killswitch(plan(ActionType::ReplyText), false, input, hints)
            .context_hints.empty());
}

TEST_CASE("judge::the_persona_brief") {
  core::CompanionPersona p = judge_persona();
  p.genome.art_metadata = Value::parse(R"({"gender":" 女 ","age":22,"mbti":"INFP",
      "speech_style":"软糯爱撒娇","quirks":["摸头杀","突然沉默"]})");
  p.genome.tip_personality = "傲娇";
  CHECK(pipeline::build_persona_brief(p) ==
        "[角色人格] Mia，女，22岁，INFP\n说话风格：软糯爱撒娇\n口癖：摸头杀、突然沉默\n"
        "打赏人格：傲娇");
  p.genome.name = " ";
  p.genome.art_metadata = Value::parse(R"({"gender":"","mbti":"INFP","speech_style":"  "})");
  p.genome.tip_personality = " ";
  CHECK(pipeline::build_persona_brief(p) == "[角色人格] INFP");
  p.genome.art_metadata = Value::object();
  p.genome.tip_personality = std::nullopt;
  CHECK(pipeline::build_persona_brief(p).empty());
  p.genome.name = "Mia";
  CHECK(pipeline::build_persona_brief(p) == "[角色人格] Mia");
}

// Every line there can be, in its place.
TEST_CASE("judge::the_whole_context") {
  core::DecisionInput input = decision_input(UserAction{.value = UserAction::Kiss{}});
  message_of(input).outfit = "红色旗袍";
  input.persona.items = {
      {.kind = core::ItemKind::Clothing, .name = "红色旗袍", .gifted = true},
      {.kind = core::ItemKind::Item, .name = "吉他", .gifted = false},
  };
  input.affinity.relationship.status = core::RelationshipStatus::Dating;
  input.affinity.relationship.cold_war_since = core::Timestamp::from_timestamp(0);
  input.signals = {.message_count = 50,
                   .hours_since_last_message = 1.25,
                   .ghost_streak = 2,
                   .hours_since_last_ghost = 5.0};
  const std::string recent = pipeline::render_product_qa_pairs(
      std::vector<std::pair<std::string, std::string>>{{"这是什么", "这是……"}, {"q", "a"}});
  const std::string ctx = pipeline::build_pde_ctx({.transcript = "用户: hi\nAI: hey",
                                                   .scene = "",
                                                   .images_in_window = 2,
                                                   .last_assistant_is_image = true},
                                                  input,
                                                  {.image_available = true,
                                                   .product_qa_recent = recent,
                                                   .body_state = "1 支烟，烟劲很足，正在劲头上",
                                                   .needs = Needs{.social = NeedLevel::Low,
                                                                  .emotional = NeedLevel::High,
                                                                  .outing = NeedLevel::Mid,
                                                                  .indulgence = NeedLevel::High},
                                                   .event = "临时接到工作",
                                                   .decided = core::ActionResponse::Accept});
  CHECK(ctx == "[角色人格] Mia\n打赏人格：normal\n\n"
               "[你的物品] 「吉他」\n[你的衣柜] 「红色旗袍」（对方送的）\n\n"
               "[最近对话]\n用户: hi\nAI: hey\n\n"
               "[亲密度] 当前档位=第 2 档\n"
               "[耐心] 当前档位=低\n"
               "[关系] 状态=伴侣；冷战中=是\n"
               "[信号] message_count=50 hours_since_last_message=1.2 ghost_streak=2 "
               "hours_since_last_ghost=5.0\n"
               "[图片能力] 本轮可发图=是\n"
               "[近期图片] 最近8条消息内已发图=2 张；上一条 AI "
               "消息是图片=是（以本行计数为准，对话记录里的图片标记仅供参考）\n"
               "[产品咨询] 本轮可答产品问题=是\n"
               "[最近产品咨询]\n用户: 这是什么\n回答: 这是……\n用户: q\n回答: a\n"
               "[需求] 社交欲=低 情感需求=高 外出=中 享受=高\n"
               "[近期事件] 临时接到工作\n"
               "[身体状态] 1 支烟，烟劲很足，正在劲头上\n"
               "[用户动作] 对方凑过来想亲你，这次你会答应\n"
               "[指定穿着] 「红色旗袍」\n\n"
               "[用户最新消息]\n在吗");
}

// The lines whose absence is itself a signal stay, and no others.
TEST_CASE("judge::the_barest_context") {
  core::DecisionInput input = decision_input();
  input.persona.genome.name = "";
  input.persona.genome.tip_personality = std::nullopt;
  input.affinity = make_affinity(0.033, 0.033, 0.033, 0.033, 0.5, 0.033);
  CHECK(ctx_of(input) == "[最近对话]\n（无）\n\n"
                         "[亲密度] 当前档位=第 1 档\n"
                         "[耐心] 当前档位=中\n"
                         "[信号] message_count=10 hours_since_last_message=1.0 ghost_streak=0 "
                         "hours_since_last_ghost=none\n"
                         "[图片能力] 本轮可发图=否\n"
                         "[近期图片] 最近8条消息内已发图=0 张；上一条 AI "
                         "消息是图片=否（以本行计数为准，对话记录里的图片标记仅供参考）\n"
                         "[需求] 尚未判定\n\n"
                         "[用户最新消息]\n在吗");
  input.event = core::Event{core::Event::AppOpen{}};
  CHECK(ctx_of(input).ends_with("[用户最新消息]\n"));
}

TEST_CASE("judge::the_relationship_line") {
  const auto ctx = [](core::RelationshipStatus status, bool cold_war) {
    core::DecisionInput input = decision_input();
    input.affinity.relationship.status = status;
    if (cold_war) {
      input.affinity.relationship.cold_war_since = core::Timestamp::from_timestamp(0);
    }
    return ctx_of(input);
  };
  CHECK(ctx(core::RelationshipStatus::Engaged, false)
            .contains("\n[关系] 状态=已订婚；冷战中=否\n[信号] "));
  CHECK(ctx(core::RelationshipStatus::None, true).contains("\n[关系] 冷战中=是\n[信号] "));
  CHECK_FALSE(ctx(core::RelationshipStatus::None, false).contains("[关系]"));
}

TEST_CASE("judge::the_buckets_follow_the_affinity") {
  core::DecisionInput input = decision_input();
  for (const auto& [score, rung] : {std::pair{0.05, 1}, {0.5, 2}, {0.95, 3}}) {
    input.affinity = make_affinity(score, score, score, 0.0, 0.5, 0.0);
    CHECK(ctx_of(input).contains(std::format("[亲密度] 当前档位=第 {} 档\n", rung)));
  }
  for (const auto& [patience, band] :
       {std::pair{0.349, "低"}, {0.35, "中"}, {0.649, "中"}, {0.65, "高"}}) {
    input.affinity.patience = patience;
    CHECK(ctx_of(input).contains(std::format("[耐心] 当前档位={}\n", band)));
  }
}

TEST_CASE("judge::the_optional_lines") {
  const core::DecisionInput input = decision_input();
  const std::string empty = ctx_of(input, {.image_available = false,
                                           .product_qa_recent = "",
                                           .body_state = std::nullopt,
                                           .needs = std::nullopt,
                                           .event = std::nullopt,
                                           .decided = std::nullopt});
  CHECK(empty.contains("[产品咨询] 本轮可答产品问题=是\n[需求] "));
  const std::string rated = ctx_of(input, {.image_available = false,
                                           .product_qa_recent = std::nullopt,
                                           .body_state = std::nullopt,
                                           .needs = Needs{.social = NeedLevel::Mid,
                                                          .emotional = NeedLevel::Mid,
                                                          .outing = NeedLevel::Low,
                                                          .indulgence = NeedLevel::Mid},
                                           .event = std::nullopt,
                                           .decided = std::nullopt});
  CHECK(rated.contains("[需求] 社交欲=中 情感需求=中 外出=低\n"));
}

TEST_CASE("judge::the_inputs_snapshot") {
  core::Affinity a = make_affinity(0.5, 0.25, 0.25, 0.5, 0.75, 0.5);
  a.relationship.status = core::RelationshipStatus::Engaged;
  a.relationship.cold_war_since = core::Timestamp::from_timestamp(0);
  const Needs needs{.social = NeedLevel::Mid,
                    .emotional = NeedLevel::Low,
                    .outing = NeedLevel::Mid,
                    .indulgence = NeedLevel::High};
  CHECK(pipeline::pde_inputs_snapshot(a, needs) ==
        Value::parse(R"({"v":1,"intimacy_rung":3,"patience_band":"high",
          "relationship_status":"engaged","cold_war":true,"bond":0.25,"chemistry":0.5,
          "axes":{"warmth":0.5,"trust":0.25,"intrigue":0.25,"intimacy":0.5,"patience":0.75,
            "tension":0.5},
          "needs":{"social":"mid","emotional":"low","outing":"mid","indulgence":"high"}})"));
  const Value bare = pipeline::pde_inputs_snapshot(core::Affinity::unrecorded(), std::nullopt);
  CHECK(bare["needs"].is_null());
  CHECK(bare["relationship_status"] == "none");
  CHECK(bare["cold_war"] == false);
}

TEST_CASE("judge::the_audit_payload_of_a_verdict") {
  CHECK(payload(R"({"action":"reply_text","inner_state":"x"})") ==
        R"({"action":"reply_text","image_ref":"face","inner_state":"x","nudges":null,)"
        R"("reasoning":null})");
  // The mode and the dice are the finished plan's, the rest what the judge said.
  CHECK(payload(R"({"action":"reply_image","inner_state":"x","reply_mode":"listen","reason":"r",
                    "image_ref":"previous","aspect_ratio":"1:1","clothing":"c",
                    "action_response":"refuse","needs":{"social":"low","emotional":"mid",
                    "outing":"high"}})",
                "想过", core::ReplyMode::Judge,
                core::TurnNudges{.affirm = true, .share_slice = false, .open_question = true}) ==
        R"({"action":"reply_image","action_response":"refuse","aspect_ratio":"1:1",)"
        R"("clothing":"c","image_ref":"previous","inner_state":"x",)"
        R"("needs":{"emotional":"mid","outing":"high","social":"low"},)"
        R"("nudges":{"affirm":true,"open_question":true,"share_slice":false},)"
        R"("reason":"r","reasoning":"想过","reply_mode":"judge"})");
}

TEST_CASE("judge::the_audit_payload_without_a_verdict") {
  const auto of = [](std::optional<std::string> raw, std::string reasoning) {
    return pipeline::pde_audit_payload(run_of(std::nullopt, std::move(raw), std::move(reasoning)),
                                       std::nullopt, std::nullopt);
  };
  CHECK(of("nope", "") == Value("nope"));
  CHECK(of("nope", "想") == Value::parse(R"({"raw":"nope","reasoning":"想"})"));
  CHECK(of(std::nullopt, "想") == Value::parse(R"({"reasoning":"想"})"));
  CHECK(of(std::nullopt, "") == std::nullopt);
}

TEST_CASE("judge::the_audit_names_of_actions") {
  CHECK(pipeline::action_type_audit_str(ActionType::ReplyText) == "reply_text");
  CHECK(pipeline::action_type_audit_str(ActionType::Ghost) == "ghost");
  CHECK(pipeline::action_type_audit_str(ActionType::ReplyImage) == "reply_image");
  CHECK(pipeline::action_type_audit_str(ActionType::ReplyTextImage) == "reply_text_image");
  CHECK(pipeline::action_type_audit_str(ActionType::Proactive) == "proactive");
  CHECK(pipeline::action_type_audit_str(ActionType::ProductQa) == "product_qa");
  CHECK(as_str(PdeAction::ReplyTextImage) == "reply_text_image");
}

TEST_CASE("judge::the_request_and_the_walk_of_the_chain", "[db]") {
  const eros::store::testing::TestDatabase database;
  const eros::llm::testing::FakeProvider provider(Value::parse(R"~({"rules":[
    {"match":{"model":"judge/a"},"respond":{"chunks":[
      {"data":"data: {\"id\":\"gen-a\",\"choices\":[{\"delta\":{\"content\":\"no idea\"}}]}\n\ndata: [DONE]\n\n"}]}},
    {"match":{"model":"judge/b"},"respond":{"chunks":[
      {"data":"data: {\"id\":\"gen-b\",\"choices\":[{\"delta\":{\"content\":\"{\\\"action\\\":\\\"ghost\\\"}\"}}]}\n\ndata: [DONE]\n\n"}]}},
    {"match":{"model":"judge/b"},"respond":{"chunks":[
      {"data":"data: {\"id\":\"gen-c\",\"choices\":[{\"delta\":{\"content\":\"{\\\"action\\\":\\\"ghost\\\"}\"}}]}\n\ndata: [DONE]\n\n"}]}}
  ]})~"));
  asio::io_context io;
  const eros::store::Pool pool =
      run_until_done(io, eros::store::testing::seeded_pool(database.url(), ""));
  const eros::server::AppState state = eros::server::testing::provider_state(pool, provider);

  const auto run = [&](std::vector<std::string> fallback, std::string model, bool structured) {
    eros::llm::model_config::ResolvedPde pde{};
    pde.model = std::move(model);
    pde.fallback_model = std::move(fallback);
    pde.temperature = 0.25;
    pde.max_tokens = 300;
    pde.decision_prompt = "decide";
    pde.structured_output = structured;
    pde.timeout = std::chrono::seconds(10);
    auto ended =
        asio::co_spawn(asio::make_strand(io),
                       pipeline::run_pde_decision(
                           state, eros::store::testing::id("00000000-0000-0000-0000-0000000000d1"),
                           std::move(pde), "the turn", [](const std::string&) {}),
                       asio::use_future);
    io.restart();
    while (ended.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
      io.run_one();
    }
    return ended.get();
  };

  const auto walked = run({"judge/b"}, "judge/a", true);
  CHECK(walked.status == PdeStatus::Ok);
  REQUIRE(walked.verdict);
  CHECK(walked.verdict->action == PdeAction::Ghost);
  CHECK(walked.generation_id == "gen-b");
  CHECK(run({}, "judge/b", false).status == PdeStatus::Ok);

  const auto requests = provider.requests();
  REQUIRE(requests.size() == 3);
  const Value& body = requests[0]["body"];
  CHECK(body["messages"][0]["content"] == "decide");
  CHECK(body["messages"][1]["content"] == "the turn");
  CHECK(body["temperature"] == 0.25);
  CHECK(body["max_tokens"] == 300);
  CHECK(body["response_format"] == pipeline::pde_response_format());
  CHECK_FALSE(requests[2]["body"].contains("response_format"));
}
