// SPDX-License-Identifier: MIT
// The group director: what it is told, what its answer becomes, and the row its run leaves, over a
// migrated database and the fake provider.
#include "pipeline/group_director.hpp"
#include "pipeline/reasoning_call.hpp"
#include "support/pipeline_test.hpp"
#include "support/repo_test.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/group.hpp"
#include "eros/core/json.hpp"
#include "eros/core/types.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace core = eros::core;
namespace pipeline = eros::server::pipeline;
using core::ActionType;
using core::BondLabel;
using core::ChemistryLabel;
using core::Value;
using eros::llm::failure::AttemptFailure;
using eros::llm::failure::GatewayError;
using eros::llm::failure::GatewayKind;
using eros::server::testing::answers;
using eros::server::testing::Bench;
using eros::server::testing::refuses;
using eros::server::testing::script;
using eros::store::testing::id;
using eros::store::testing::must;
using pipeline::DirectorRun;
using pipeline::DirectorSeat;
using pipeline::PdeStatus;
using Texts = std::vector<std::string>;

constexpr std::string_view kUser = "00000000-0000-0000-0000-0000000000c1";
constexpr std::string_view kGroup = "00000000-0000-0000-0000-0000000000e1";
constexpr std::string_view kMessage = "00000000-0000-0000-0000-0000000000f1";
constexpr std::string_view kGroupRows = R"(
INSERT INTO engine.chat_sessions (id, user_id, channel) VALUES
  ('00000000-0000-0000-0000-0000000000e1', '00000000-0000-0000-0000-0000000000c1', 'group');
INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000e1', 'user', '嗨');
)";

DirectorSeat seat(std::string_view name, std::optional<std::string_view> personality = {}) {
  return {
      .name = name,
      .personality = personality,
      .bond = BondLabel::Friend,
      .chemistry = ChemistryLabel::Spark,
      .rung = 1,
  };
}

// `model` streams `reasoning`, a frame each, then `content` under the generation `gen-<model>`.
Value directs(std::string_view model, const Texts& reasoning, std::string_view content) {
  Value respond = Value::parse(R"({"chunks":[]})");
  const auto add = [&](const Value& frame) {
    Value chunk = Value::object();
    chunk["data"] = "data: " + frame.dump() + "\n\n";
    respond["chunks"].push_back(std::move(chunk));
  };
  for (const std::string& piece : reasoning) {
    Value frame = Value::parse(R"({"choices":[{"delta":{}}]})");
    frame["choices"][0]["delta"]["reasoning"] = piece;
    add(frame);
  }
  Value last = Value::parse(R"({"choices":[{"delta":{}}]})");
  last["choices"][0]["delta"]["content"] = content;
  last["id"] = "gen-" + std::string(model);
  add(last);
  respond["chunks"].push_back(Value::parse(R"({"data":"data: [DONE]\n\n"})"));
  return answers(model, std::move(respond), 100);
}

eros::llm::model_config::ResolvedGroupDirector resolved(Texts fallback, bool structured = true) {
  eros::llm::model_config::ResolvedGroupDirector out{};
  out.model = "dir-a";
  out.fallback_model = std::move(fallback);
  out.temperature = 0.5;
  out.max_tokens = 4000;
  out.director_prompt = "direct";
  out.structured_output = structured;
  return out;
}

struct Directed {
  DirectorRun run;
  Texts reasoning;
};

Directed direct(Bench& bench, eros::llm::model_config::ResolvedGroupDirector director,
                std::size_t seats) {
  Texts reasoning;
  DirectorRun run = bench.run(pipeline::run_director(
      bench.state(), id(kGroup), std::move(director), "ctx", seats,
      [&reasoning](std::string piece) { reasoning.push_back(std::move(piece)); }));
  return {.run = std::move(run), .reasoning = std::move(reasoning)};
}

// The run in which one model says `answer` to a turn of `seats` seats.
DirectorRun answered(std::string_view answer, std::size_t seats) {
  Bench bench(script({directs("dir-a", {}, answer)}), "", kGroupRows);
  return direct(bench, resolved({}), seats).run;
}

std::vector<std::size_t> seats_of(const pipeline::DirectorCast& cast) {
  std::vector<std::size_t> out;
  out.reserve(cast.cues.size());
  for (const core::Cue& cue : cast.cues) {
    out.push_back(cue.seat);
  }
  return out;
}

} // namespace

TEST_CASE("group_director::the_whole_context") {
  const std::vector<DirectorSeat> seats{
      {
          .name = "小美",
          .personality = "活泼",
          .bond = BondLabel::Friend,
          .chemistry = ChemistryLabel::Crush,
          .rung = 2,
      },
      {
          .name = "阿哲",
          .personality = std::nullopt,
          .bond = BondLabel::Acquaintance,
          .chemistry = ChemistryLabel::Spark,
          .rung = 1,
      },
  };
  const Texts mentions{"阿哲"};
  CHECK(pipeline::director_context("周末爬山", seats, true, "用户：早\n小美：早呀", mentions,
                                   "去哪爬？") ==
        "[群聊] 周末爬山\n"
        "[成员]\n"
        "- m1：小美（活泼）bond=friend chemistry=crush 亲密度=第 2 档\n"
        "- m2：阿哲 bond=acquaintance chemistry=spark 亲密度=第 1 档\n"
        "[图片能力] 本轮可发图=是\n"
        "[同框] 发图的发言人可用 with 指定一位同框成员（m1/m2），独自一人或不发图时为 null\n"
        "[最近群聊]\n"
        "用户：早\n小美：早呀\n"
        "[用户点名] 阿哲\n"
        "\n"
        "[用户最新消息]\n"
        "去哪爬？");
}

TEST_CASE("group_director::the_barest_context") {
  // A blank personality and a blank transcript count as none, a personality is trimmed, and the
  // transcript is not.
  const std::vector<DirectorSeat> seats{seat("小美", " 　"), seat("阿哲", " 活泼\n")};
  CHECK(pipeline::director_context(std::nullopt, seats, false, " 　\n", {}, "嗨") ==
        "[成员]\n"
        "- m1：小美 bond=friend chemistry=spark 亲密度=第 1 档\n"
        "- m2：阿哲（活泼）bond=friend chemistry=spark 亲密度=第 1 档\n"
        "[图片能力] 本轮可发图=否\n"
        "[最近群聊]\n"
        "（无）\n"
        "\n"
        "[用户最新消息]\n"
        "嗨");
  const Texts two{"小美", "阿哲"};
  const std::string padded = pipeline::director_context("", seats, false, " a ", two, "");
  CHECK(padded.starts_with("[群聊] \n[成员]\n"));
  CHECK(padded.ends_with("[最近群聊]\n a \n[用户点名] 小美、阿哲\n\n[用户最新消息]\n"));
}

TEST_CASE("group_director::the_context_names_seven_handles") {
  const std::vector<DirectorSeat> seats(core::MAX_GROUP_MEMBERS, seat("小美"));
  CHECK(pipeline::director_context(std::nullopt, seats, true, "", {}, "嗨")
            .contains("指定一位同框成员（m1/m2/m3/m4/m5/m6/m7），"));
}

TEST_CASE("group_director::the_response_format_enumerates_the_seated_handles") {
  CHECK(pipeline::director_response_format(2) == Value::parse(R"({
    "type": "json_schema",
    "json_schema": {"name": "group_director", "strict": true, "schema": {
      "type": "object", "additionalProperties": false, "required": ["speakers", "reason"],
      "properties": {
        "speakers": {"type": "array", "items": {
          "type": "object", "additionalProperties": false,
          "required": ["member", "action", "inner_state", "reply_mode", "clothing", "with"],
          "properties": {
            "member": {"type": "string", "enum": ["m1", "m2"]},
            "action": {"type": "string",
                       "enum": ["reply_text", "reply_image", "reply_text_image"]},
            "inner_state": {"type": ["string", "null"]},
            "reply_mode": {"type": ["string", "null"],
                           "enum": ["listen", "follow", "ask", "judge", null]},
            "clothing": {"type": ["string", "null"]},
            "with": {"type": ["string", "null"], "enum": ["m1", "m2", null]}}}},
        "reason": {"type": ["string", "null"]}}}}
  })"));
}

TEST_CASE("group_director::reasoning_streams_then_the_verdict_is_cast", "[db]") {
  Bench bench(script({
                  directs("dir-a", {"小美最熟，", "让她先说"},
                          R"({"speakers":[{"member":"m2","action":"reply_text_image",)"
                          R"("inner_state":"开心","reply_mode":"ask","clothing":null,)"
                          R"("with":"m1"}],"reason":"熟"})"),
              }),
              "", kGroupRows);
  const auto [run, reasoning] = direct(bench, resolved({}), 2);
  CHECK(reasoning == Texts{"小美最熟，", "让她先说"});
  CHECK(run.status == PdeStatus::Ok);
  CHECK(run.reasoning == "小美最熟，让她先说");
  CHECK(run.generation_id == "gen-dir-a");
  CHECK(bench.text("SELECT concat_ws('|', task, session_id) FROM engine.llm_generations") ==
        "group_director|" + std::string(kGroup));

  const auto cast = pipeline::director_cast(run, 2, true);
  CHECK(cast.status == "ok");
  REQUIRE(cast.cues.size() == 1);
  CHECK(cast.cues[0].seat == 1);
  CHECK(cast.cues[0].action == ActionType::ReplyTextImage);
  CHECK(cast.cues[0].with == 0);
  // Without a picture on offer the same verdict is one of text.
  const auto text_only = pipeline::director_cast(run, 2, false);
  REQUIRE(text_only.cues.size() == 1);
  CHECK(text_only.cues[0].action == ActionType::ReplyText);
  CHECK(text_only.cues[0].with == std::nullopt);

  const auto requests = bench.provider().requests();
  REQUIRE(requests.size() == 1);
  const Value& body = requests[0]["body"];
  CHECK(body["model"] == "dir-a");
  CHECK(body["stream"] == true);
  CHECK(body["temperature"] == 0.5);
  CHECK(body["max_tokens"] == 4000);
  CHECK(body["response_format"] == pipeline::director_response_format(2));
  CHECK(body["messages"] ==
        Value::parse(R"([{"role":"system","content":"direct"},{"role":"user","content":"ctx"}])"));
}

TEST_CASE("group_director::no_schema_when_structured_output_is_off", "[db]") {
  Bench bench(script({directs("dir-a", {}, R"({"speakers":[]})")}), "", kGroupRows);
  direct(bench, resolved({}, false), 1);
  const auto requests = bench.provider().requests();
  REQUIRE(requests.size() == 1);
  CHECK_FALSE(requests[0]["body"].contains("response_format"));
}

TEST_CASE("group_director::members_that_are_not_seated_or_come_twice", "[db]") {
  const DirectorRun run = answered(R"({"speakers":[)"
                                   R"({"member":"m4","action":"reply_text"},)"
                                   R"({"member":"小美","action":"reply_text"},)"
                                   R"({"member":" m3 ","action":"reply_text","reply_mode":"ask"},)"
                                   R"({"member":"m1","action":"reply_text"},)"
                                   R"({"member":"m3","action":"reply_image"}]})",
                                   3);
  const auto cast = pipeline::director_cast(run, 3, true);
  CHECK(cast.status == "ok");
  CHECK(seats_of(cast) == std::vector<std::size_t>{2, 0});
  // The first entry of a member stands.
  CHECK(cast.cues[0].action == ActionType::ReplyText);
  CHECK(cast.cues[0].reply_mode == core::ReplyMode::Ask);
}

TEST_CASE("group_director::an_empty_cast_is_everyone", "[db]") {
  for (const std::string_view answer : {
           R"({"speakers":[],"reason":"没人"})",
           R"({"speakers":[{"member":"m9","action":"reply_text"}]})",
       }) {
    CAPTURE(answer);
    const DirectorRun run = answered(answer, 3);
    // A verdict was read, so the run is a good one and no other model is asked.
    CHECK(run.status == PdeStatus::Ok);
    const auto cast = pipeline::director_cast(run, 3, true);
    CHECK(cast.status == "empty");
    CHECK(cast.cues == core::fallback_cues(3));
  }
}

TEST_CASE("group_director::a_verdict_in_a_fence_is_read_and_one_in_prose_is_not", "[db]") {
  const std::string verdict = R"({"speakers":[{"member":"m2","action":"reply_text"}]})";
  const DirectorRun fenced = answered("```json\n" + verdict + "\n```", 2);
  CHECK(seats_of(pipeline::director_cast(fenced, 2, false)) == std::vector<std::size_t>{1});

  // Unlike the judge of a 1:1 turn, the director's object is not looked for in prose, and one bad
  // entry refuses the whole verdict.
  for (const std::string& answer : Texts{
           "好的：" + verdict,
           verdict + " 就这样",
           R"({"speakers":[{"member":"m1","action":"reply_text"},{"member":"m2"}]})",
           R"({"speakers":[{"member":"m1","action":"ghost"}]})",
       }) {
    CAPTURE(answer);
    const DirectorRun run = answered(answer, 2);
    CHECK(run.status == PdeStatus::ParseError);
    CHECK(run.raw == answer);
    const auto cast = pipeline::director_cast(run, 2, false);
    CHECK(cast.status == "parse_error");
    CHECK(cast.cues == core::fallback_cues(2));
  }
}

TEST_CASE("group_director::an_unread_answer_gives_way_to_the_next_model", "[db]") {
  Bench bench(
      script({
          directs("dir-a", {"甲"}, "m1 先说"),
          directs("dir-b", {"乙"}, R"({"speakers":[{"member":"m1","action":"reply_text"}]})"),
      }),
      "", kGroupRows);
  const auto [run, reasoning] = direct(bench, resolved({"dir-b"}), 2);
  CHECK(run.status == PdeStatus::Ok);
  CHECK(run.generation_id == "gen-dir-b");
  CHECK(reasoning == Texts{"甲", "乙"});
  CHECK(seats_of(pipeline::director_cast(run, 2, false)) == std::vector<std::size_t>{0});
}

TEST_CASE("group_director::the_audit_payload") {
  DirectorRun run;
  CHECK(pipeline::director_audit_payload(run) == std::nullopt);
  run.reasoning = "想";
  CHECK(pipeline::director_audit_payload(run) == Value::parse(R"({"reasoning":"想"})"));
  run.raw = "m1 先说";
  CHECK(pipeline::director_audit_payload(run) ==
        Value::parse(R"({"raw":"m1 先说","reasoning":"想"})"));
  run.reasoning.clear();
  CHECK(pipeline::director_audit_payload(run) ==
        Value::parse(R"({"raw":"m1 先说","reasoning":null})"));
  run.raw.reset();
  run.verdict = core::parse_verdict(
      R"({"speakers":[{"member":"m1","action":"reply_image","with":"m2"}],"other":1})");
  CHECK(pipeline::director_audit_payload(run) ==
        Value::parse(R"({"speakers":[{"member":"m1","action":"reply_image","inner_state":null,)"
                     R"("reply_mode":null,"clothing":null,"with":"m2"}],"reason":null,)"
                     R"("reasoning":null})"));
}

TEST_CASE("group_director::a_run_leaves_its_row", "[db]") {
  Bench bench(script({refuses("dir-a"), directs("dir-b", {"想"}, "m1 先说")}), "", kGroupRows);
  auto [run, reasoning] = direct(bench, resolved({"dir-b"}), 1);
  CHECK(run.failures.size() == 1);
  const std::string status(pipeline::director_cast(run, 1, false).status);
  bench.run(pipeline::record_director_event(bench.state().pool, id(kUser), id(kGroup), id(kMessage),
                                            status, std::move(run),
                                            Value::parse(R"({"image_available":false})")));
  CHECK(Value::parse(bench.text("SELECT (to_jsonb(e) - 'id' - 'run_id' - 'created_at')::text "
                                "FROM engine.companion_decision_events e")) == [&] {
    Value want = Value::parse(R"({"status":"parse_error","action":null,
            "proposed_action":null,"payload":{"raw":"m1 先说","reasoning":"想"},
            "inputs":{"image_available":false},"generation_id":"gen-dir-b","gateway_errors":null})");
    want["user_id"] = kUser;
    want["session_id"] = kGroup;
    want["message_id"] = kMessage;
    want["llm_attempts"] =
        Value::parse(bench.text("SELECT llm_attempts::text FROM engine.companion_decision_events"));
    return want;
  }());
  CHECK(bench.text("SELECT concat_ws('|', jsonb_array_length(llm_attempts), "
                   "llm_attempts->0->>'task', llm_attempts->0->>'model', "
                   "substr(run_id::text, 15, 1)) FROM engine.companion_decision_events") ==
        "1|group_director|dir-a|4");
}

TEST_CASE("group_director::a_row_that_cannot_be_written_is_logged", "[db]") {
  Bench bench(script({}), "", kGroupRows);
  DirectorRun run;
  run.failures.push_back(AttemptFailure{
      .value =
          GatewayError{
              .task = "group_director",
              .model = "dir-a",
              .kind = GatewayKind::OpenTimeout,
              .message = "late",
          },
  });
  // No such message: the row's reference refuses it.
  bench.run(pipeline::record_director_event(bench.state().pool, id(kUser), id(kGroup), id(kUser),
                                            "gateway_error", std::move(run), Value::object()));
  CHECK(bench.text("SELECT count(*)::text FROM engine.companion_decision_events") == "0");
  CHECK(bench.logged().contains("group director: decision-event audit write failed: "));
}
