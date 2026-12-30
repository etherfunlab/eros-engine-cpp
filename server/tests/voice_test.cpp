// SPDX-License-Identifier: MIT
// Voice turns: the blocks of the prompt, what a call begins with and keeps, the chain of models,
// what a client that leaves or cuts in leaves behind, and what the two routes refuse. The texts of
// the prompt's blocks are upstream's, from the tests of `pipeline/voice.rs`.
#include "pipeline/voice.hpp"

#include "app_state.hpp"
#include "config/env.hpp"
#include "pipeline/frames.hpp"
#include "support/app_test.hpp"
#include "support/fake_provider.hpp"
#include "support/filter_turn.hpp"
#include "support/http_server.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/route_server.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/effects.hpp"
#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <format>
#include <future>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace core = eros::core;
namespace pipeline = eros::server::pipeline;
using core::Habits;
using core::NeedLevel;
using core::Needs;
using core::RecallGate;
using core::Value;
using eros::server::config::Env;
using eros::server::testing::answers_nothing;
using eros::server::testing::Client;
using eros::server::testing::fails;
using eros::server::testing::FilterTurn;
using eros::server::testing::Reply;
using eros::server::testing::RouteServer;
using eros::server::testing::script;
using eros::server::testing::slow_write;
using eros::server::testing::streams;
using eros::server::testing::turn_user;
using eros::server::testing::unwrap;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;
using pipeline::BootstrapPlan;
using pipeline::plan_bootstrap;
using pipeline::render_bootstrap;
using pipeline::render_recall_block;
using pipeline::VoiceBootstrap;
using pipeline::VoiceTurn;
using namespace std::chrono_literals;
using Texts = std::vector<std::string>;

// Every line at its top tier: the gate withholds nothing.
constexpr RecallGate kOpen{.bond_tier = 5, .chem_tier = 5};

VoiceBootstrap snapshot(Texts insights, std::optional<std::string> prev_call = std::nullopt) {
  return {
      .insights = std::move(insights),
      .prev_call = std::move(prev_call),
      .created_at = at("2026-10-01T00:00:00Z"),
  };
}

core::ActiveEffect cigarette() {
  return {
      .item = core::GivenItem::Cigarette,
      .name = std::nullopt,
      .quantity = 1,
      .level = 3,
      .phase = core::EffectPhase::Peak,
      .step = 1,
      .steps = 1,
  };
}

core::PersonaGenome genome() {
  return {
      .id = std::nullopt,
      .name = "Mia",
      .system_prompt = "You are Mia.",
      .tip_personality = std::nullopt,
      .art_metadata = Value::object(),
  };
}

} // namespace

TEST_CASE("voice::what_is_worth_recalling_for") {
  const auto chars = pipeline::recall_query_chars;
  CHECK(chars("嗯") == 1);
  CHECK(chars("ok") == 2);
  CHECK(chars("嗯嗯，好～") == 3);
  CHECK(chars("哈哈哈哈") == 4);
  CHECK(chars("带我去东京吧") == 6);
  CHECK(chars(" a1\tb\n!?…「」") == 3);
  CHECK(chars("") == 0);
}

TEST_CASE("voice::the_recall_block") {
  CHECK(render_recall_block({{"客观事实", {"住在上海"}}}, {"一起看过电影"}) ==
        "[user_profile]\n[客观事实]\n- 住在上海\n\n[shared_memories]\n- 一起看过电影");
  CHECK(render_recall_block({{"偏好", {"喜欢猫"}}}, {}) == "[user_profile]\n[偏好]\n- 喜欢猫");
  CHECK(render_recall_block({}, {"聊到深夜"}) == "[shared_memories]\n- 聊到深夜");
  // What the profile holds is not said twice.
  CHECK(render_recall_block({{"偏好", {"喜欢猫"}}}, {"喜欢猫", "聊到深夜"}) ==
        "[user_profile]\n[偏好]\n- 喜欢猫\n\n[shared_memories]\n- 聊到深夜");
  CHECK(render_recall_block({}, {}) == std::nullopt);
  CHECK(render_recall_block({{"偏好", {"   "}}}, {}) == std::nullopt);
}

TEST_CASE("voice::the_bootstrap_block") {
  VoiceBootstrap all = snapshot({"城市：上海", " ", " 职业：设计师 "}, "用户：你好\n她：嗨呀");
  all.story = "开场。\n弧线。";
  all.effects = {cigarette()};
  all.needs = Needs{.social = NeedLevel::High,
                    .emotional = NeedLevel::High,
                    .outing = NeedLevel::Mid,
                    .indulgence = NeedLevel::Mid};
  CHECK(render_bootstrap(all, kOpen, {}) ==
        "[关于他]\n- 城市：上海\n- 职业：设计师\n\n[你们的故事]\n开场。\n弧线。\n\n"
        "[上次通话]\n用户：你好\n她：嗨呀\n\n"
        "[身体状态]\n1 支烟，烟劲很足，正在劲头上\n此刻的需要：想找人说说话；很想被在乎");

  CHECK(render_bootstrap(snapshot({"城市：上海"}), kOpen, {}) == "[关于他]\n- 城市：上海");
  CHECK(render_bootstrap(snapshot({}, "用户：你好"), kOpen, {}) == "[上次通话]\n用户：你好");
  VoiceBootstrap one = snapshot({});
  one.story = "开场。";
  CHECK(render_bootstrap(one, kOpen, {}) == "[你们的故事]\n开场。");
  one = snapshot({});
  one.effects = {cigarette()};
  CHECK(render_bootstrap(one, kOpen, {}) == "[身体状态]\n1 支烟，烟劲很足，正在劲头上");
  one = snapshot({});
  one.needs = all.needs;
  CHECK(render_bootstrap(one, kOpen, {}) == "[身体状态]\n此刻的需要：想找人说说话；很想被在乎");
  one = snapshot({"  "}, "   \n ");
  one.story = " \n";
  CHECK(render_bootstrap(one, kOpen, {}) == std::nullopt);

  const VoiceBootstrap intimate = snapshot({"职业：设计师", "性癖：束缚", "家庭：独生女"});
  CHECK(render_bootstrap(intimate, RecallGate::STRANGER, {}) == "[关于他]\n- 职业：设计师");
  CHECK(render_bootstrap(intimate, RecallGate{.bond_tier = 3, .chem_tier = 4}, {}) ==
        "[关于他]\n- 职业：设计师\n- 性癖：束缚\n- 家庭：独生女");
}

// The time of the snapshot picks the word, so it does not change during a call.
TEST_CASE("voice::a_craving_holds_for_the_call") {
  const Habits habits{.smoking = true, .alcoholic = true, .drug = true};
  VoiceBootstrap b = snapshot({});
  b.needs = Needs{.social = NeedLevel::Mid,
                  .emotional = NeedLevel::Mid,
                  .outing = NeedLevel::Mid,
                  .indulgence = NeedLevel::High};
  b.created_at = at("2026-09-21T14:13:20.1Z");
  CHECK(render_bootstrap(b, kOpen, habits) == "[身体状态]\n此刻的需要：很想抽根烟");
  b.created_at = at("2026-09-21T14:13:20.9Z");
  CHECK(render_bootstrap(b, kOpen, habits) == "[身体状态]\n此刻的需要：很想抽口大麻");
  // Before the epoch the fraction still counts from the second's start.
  b.created_at = at("1969-12-31T23:59:59.1Z");
  CHECK(render_bootstrap(b, kOpen, habits) == "[身体状态]\n此刻的需要：很想抽根烟");
}

TEST_CASE("voice::what_a_turn_does_about_the_snapshot") {
  const auto plan = [](std::string_view marker) {
    return plan_bootstrap(
        Value::parse(std::format(R"({{"is_demo":true,"voice_bootstrap":{}}})", marker)));
  };
  const auto assembles = [](std::string_view metadata) {
    return std::holds_alternative<BootstrapPlan::Assemble>(
        plan_bootstrap(Value::parse(metadata)).value);
  };
  CHECK(assembles("{}"));
  CHECK(assembles(R"({"is_demo":true})"));
  CHECK(assembles("null"));

  for (const std::string_view bad : {
           R"("not-an-object")",
           "null",
           R"({"insights":"not-a-list"})",
           R"({"insights":[]})",
           R"({"insights":[],"created_at":"yesterday"})",
           R"({"insights":[7],"created_at":"2026-10-01T00:00:00Z"})",
           R"({"insights":[],"effects":null,"created_at":"2026-10-01T00:00:00Z"})",
       }) {
    CAPTURE(bad);
    CHECK(std::holds_alternative<BootstrapPlan::Malformed>(plan(bad).value));
  }

  // One stored before a part existed, with a need since removed and a key not yet known.
  VoiceBootstrap old = snapshot({"职业：设计师"}, "用户：你好");
  old.needs = Needs{.social = NeedLevel::High,
                    .emotional = NeedLevel::High,
                    .outing = NeedLevel::Mid,
                    .indulgence = NeedLevel::Mid};
  CHECK(plan(R"({"insights":["职业：设计师"],"prev_call":"用户：你好","later":1,)"
             R"("created_at":"2026-10-01T08:00:00+08:00","needs":{"hunger":"high",)"
             R"("social":"high","stamina":"low","emotional":"high"}})")
            .value == decltype(BootstrapPlan::value)(old));

  VoiceBootstrap whole = old;
  whole.prev_session_id = id("00000000-0000-0000-0000-0000000000d2");
  whole.effects = {cigarette()};
  whole.story = "开场。";
  whole.created_at = at("2026-10-01T00:00:00.123456789Z");
  const Value stored = Value(core::Json(whole));
  CHECK(stored["created_at"] == "2026-10-01T00:00:00.123456789Z");
  CHECK(plan(stored.dump()).value == decltype(BootstrapPlan::value)(whole));
  // Every key is written, as upstream writes it.
  CHECK(Value(core::Json(snapshot({}))) ==
        Value::parse(R"({"insights":[],"prev_call":null,"prev_session_id":null,"effects":[],)"
                     R"("needs":null,"story":null,"created_at":"2026-10-01T00:00:00Z"})"));
}

TEST_CASE("voice::the_story_and_the_call_before") {
  CHECK(pipeline::story_from_arc("开场。", "弧线。") == "开场。\n弧线。");
  CHECK(pipeline::story_from_arc("开场。", " ") == "开场。");
  CHECK(pipeline::story_from_arc("", "弧线。") == "弧线。");
  CHECK(pipeline::story_from_arc("", "  \n") == std::nullopt);

  const auto row = [](std::string role, std::string content) {
    eros::store::repo::chat::ChatMessageSlim out;
    out.role = std::move(role);
    out.content = std::move(content);
    return out;
  };
  CHECK(pipeline::render_prev_call(std::vector{
            row("user", " 你好\n"), row("assistant", "嗨呀"), row("assistant", "   "),
            row("system", "ignored"), row("user", "晚安")}) == "用户：你好\n她：嗨呀\n用户：晚安");
  CHECK(pipeline::render_prev_call(std::vector{row("assistant", ""), row("tool", "x")}) ==
        std::nullopt);
}

TEST_CASE("voice::the_order_of_the_prompt") {
  const auto prompt = [](const std::optional<std::string>& bootstrap,
                         const std::optional<core::Affinity>& affinity, core::AffinityScope scope,
                         const std::optional<std::string>& recall) {
    return pipeline::build_voice_prompt(genome(), "DIRECTIVE", bootstrap, affinity, scope, recall);
  };
  const core::Affinity fresh{};
  CHECK(prompt(std::nullopt, std::nullopt, core::AffinityScope::full(), std::nullopt) ==
        "You are Mia.\n\nDIRECTIVE");
  CHECK(prompt("BEGAN", fresh, core::AffinityScope::bond(), "RECALLED") ==
        "You are Mia.\n\nDIRECTIVE\n\nBEGAN\n\nYou two are still getting to know each other; keep "
        "it light and natural.\n\nRECALLED");
  CHECK(prompt("BEGAN", fresh, core::AffinityScope::none(), std::nullopt) ==
        "You are Mia.\n\nDIRECTIVE\n\nBEGAN");
}

namespace {

constexpr std::string_view kVoice = R"(
[tasks.chat_voice]
model = "voice/one"
fallback = ["voice/two", "voice/three"]
filter_prompt = "DIRECTIVE"
temperature = 0.5
max_tokens = 200
top_p = 0.9
recall = false
)";
constexpr std::string_view kUsage = R"({"completion_tokens":1,"prompt_tokens":1,"total_tokens":2})";

core::Uuid voice_session() { return id("00000000-0000-0000-0000-0000000000d2"); }
core::Uuid voice_message() { return id("00000000-0000-0000-0000-0000000000e9"); }

// The turn's own row, a minute old.
constexpr std::string_view kSaid =
    "INSERT INTO engine.chat_messages (id, session_id, role, content, channel, client_msg_id, "
    "sent_at) VALUES ('00000000-0000-0000-0000-0000000000e9', "
    "'00000000-0000-0000-0000-0000000000d2', 'user', '带我去东京吧', 'voice', "
    "'client-message-00000000001', now() - interval '1 minute');";

// Everything a call can begin with, and a pair close enough to be told all of it.
constexpr std::string_view kKnown = R"(
UPDATE engine.persona_genomes SET art_metadata = '{"smoking": true}';
INSERT INTO engine.human_insights (user_id, occupation, love_values)
VALUES ('00000000-0000-0000-0000-0000000000c1', '设计师', '慢热');
INSERT INTO engine.relationship_arcs (instance_id, opening, arc, folded_through)
VALUES ('00000000-0000-0000-0000-0000000000b1', '开场。', '弧线。', now());
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel, last_active_at, archived)
VALUES ('00000000-0000-0000-0000-0000000000d7', '00000000-0000-0000-0000-0000000000c1',
        '00000000-0000-0000-0000-0000000000b1', 'voice', now() - interval '1 day', false),
       ('00000000-0000-0000-0000-0000000000d8', '00000000-0000-0000-0000-0000000000c1',
        '00000000-0000-0000-0000-0000000000b1', 'voice', now() - interval '2 days', false);
INSERT INTO engine.chat_messages (session_id, role, content, channel, sent_at) VALUES
  ('00000000-0000-0000-0000-0000000000d7', 'user', '你好', 'voice', now() - interval '25 hours'),
  ('00000000-0000-0000-0000-0000000000d7', 'assistant', '嗨呀', 'voice', now() - interval '24 hours'),
  ('00000000-0000-0000-0000-0000000000d8', 'user', '更早', 'voice', now() - interval '49 hours');
INSERT INTO engine.chat_messages (session_id, role, content, metadata) VALUES
  ('00000000-0000-0000-0000-0000000000d1', 'user', '给你',
   '{"action":{"type":"give","item":"cigarette","quantity":1,"response":"accept"},
     "needs":{"social":"high","emotional":"high","outing":"mid","indulgence":"mid"}}');
INSERT INTO engine.companion_affinity
  (session_id, user_id, instance_id, warmth, trust, intrigue, intimacy, patience, tension)
VALUES ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1',
        '00000000-0000-0000-0000-0000000000b1', 0.7, 0.7, 0.7, 0.7, 0.5, 0.7);
)";

constexpr std::string_view kReply =
    "SELECT COALESCE(string_agg(concat_ws('|', content, truncated, COALESCE(generation_id, '-'), "
    "assistant_action_type, channel), ';' ORDER BY sent_at), '') FROM engine.chat_messages WHERE "
    "session_id = '00000000-0000-0000-0000-0000000000d2' AND role = 'assistant' AND sent_at > "
    "now() - interval '30 minutes'";
constexpr std::string_view kMetadata = "SELECT metadata::text FROM engine.chat_sessions WHERE id = "
                                       "'00000000-0000-0000-0000-0000000000d2'";

std::string masked(const std::string& text) {
  static const std::regex ulid("[0-7][0-9A-HJKMNP-TV-Z]{25}");
  return std::regex_replace(text, ulid, "<ulid>");
}

std::string delta(std::string_view text) {
  return std::format(R"({{"type":"delta","message_id":"<ulid>","content":"{}"}})", text);
}
std::string done(bool truncated, std::string_view model, std::string_view usage = kUsage) {
  return std::format(R"({{"type":"done","message_id":"<ulid>","truncated":{},"usage":{},)"
                     R"("generation_id":"gen-{}"}})",
                     truncated, usage, model);
}
std::string failed(std::string_view code, bool retryable, std::string_view more = "") {
  return std::format(R"({{"type":"error","code":"{}","retryable":{},"message":)"
                     R"("voice generation failed on all candidates","user_message":)"
                     R"("对方暂时说不出话，请稍后再试"{}}})",
                     code, retryable, more);
}

class VoiceCall : public FilterTurn {
public:
  explicit VoiceCall(const std::vector<Value>& rules, std::string_view sql = "",
                     std::string_view config = kVoice)
      : FilterTurn(script(rules), config, std::string(kSaid) + std::string(sql)) {}

  // The turn of `voice_message()`, the session's metadata as it is now.
  VoiceTurn turn(core::MemoryScope scope = core::MemoryScope_default()) {
    return {
        .session_id = voice_session(),
        .instance_id = id("00000000-0000-0000-0000-0000000000b1"),
        .user_id = turn_user(),
        .user_message_id = voice_message(),
        .content = "带我去东京吧",
        .affinity_scope = core::AffinityScope{},
        .memory_scope = scope,
        .session_metadata = json(std::string(kMetadata)),
        .recall_budget = 10s,
    };
  }

  boost::asio::awaitable<void> task(VoiceTurn turn, Texts* frames) const {
    return pipeline::run_voice_turn(state(), std::move(turn),
                                    unwrap(state().model_config->resolve_voice()),
                                    [frames](const pipeline::ProtocolFrame& frame) {
                                      frames->push_back(masked(to_json_text(frame)));
                                    });
  }

  Texts speak(VoiceTurn turn) {
    Texts frames;
    auto ended =
        asio::co_spawn(asio::make_strand(io()), task(std::move(turn), &frames), asio::use_future);
    io().restart();
    while (ended.wait_for(0s) != std::future_status::ready) {
      io().run_one();
    }
    ended.get();
    return frames;
  }
  Texts speak() { return speak(turn()); }

  // The system prompt of the `n`th call to a chat model.
  [[nodiscard]] std::string told(std::size_t n) const {
    std::vector<std::string> prompts;
    for (const Value& request : provider().requests()) {
      if (request["body"].contains("messages")) {
        prompts.push_back(request["body"]["messages"][0]["content"]);
      }
    }
    return prompts.at(n);
  }
};

} // namespace

TEST_CASE("voice::a_turn", "[db]") {
  VoiceCall call({streams("voice/one", {{.text = "好"}, {.text = "啊"}})},
                 "INSERT INTO engine.chat_messages (session_id, role, content, channel, sent_at) "
                 "SELECT '00000000-0000-0000-0000-0000000000d2', CASE n % 2 WHEN 0 THEN 'user' "
                 "ELSE 'assistant' END, CASE n WHEN 3 THEN '' ELSE 'row ' || n END, 'voice', now() "
                 "- make_interval(hours => n) FROM generate_series(1, 9) n; "
                 // It came after the turn's own row, and is not for this turn.
                 "INSERT INTO engine.chat_messages (session_id, role, content, channel) VALUES "
                 "('00000000-0000-0000-0000-0000000000d2', 'user', 'later', 'voice');");
  CHECK(call.speak() == Texts{delta("好"), delta("啊"), done(false, "voice/one")});
  CHECK(call.text(std::string(kReply)) == "好啊|f|gen-voice/one|reply|voice");
  CHECK(call.json("SELECT metadata::text FROM engine.chat_messages WHERE user_message_id = "
                  "'00000000-0000-0000-0000-0000000000e9'") ==
        Value::parse(R"({"memory_scope":"neutral_and_relationship","affinity_scope":{)"
                     R"("warmth":true,"trust":false,"intrigue":false,"intimacy":true,)"
                     R"("patience":false,"tension":true}})"));
  CHECK(call.text("SELECT concat_ws('|', task, session_id, model, served_model, usage) FROM "
                  "engine.llm_generations") ==
        "chat_voice|00000000-0000-0000-0000-0000000000d2|voice/one|voice/one|"
        R"({"total_tokens": 2, "prompt_tokens": 1, "completion_tokens": 1})");

  const auto requests = call.provider().requests();
  REQUIRE(requests.size() == 1);
  const Value& body = requests[0]["body"];
  CHECK(body["model"] == "voice/one");
  CHECK(body["stream"] == true);
  CHECK(body["temperature"] == 0.5);
  CHECK(body["max_tokens"] == 200);
  CHECK(body["top_p"] == 0.9);
  CHECK_FALSE(body.contains("user"));
  // Eight rows up to the turn's own; the one without text is not sent.
  Texts sent;
  for (const Value& message : body["messages"]) {
    sent.push_back(std::format("{} {}", message["role"].get<std::string>(),
                               message["content"].get<std::string>()));
  }
  CHECK(sent == Texts{"system p\n\nDIRECTIVE", "assistant row 7", "user row 6", "assistant row 5",
                      "user row 4", "user row 2", "assistant row 1", "user 带我去东京吧"});
}

TEST_CASE("voice::the_chain_of_models", "[db]") {
  VoiceCall call({
      fails("voice/one", 503),
      // It said nothing, and was paid for all the same.
      streams("voice/two", {{.text = ""}}),
      streams("voice/three", {{.text = "嗯"}, {.text = "", .finish = "content_filter"}}),
  });
  CHECK(call.speak() == Texts{delta("嗯"), done(true, "voice/three")});
  CHECK(call.asked() == Texts{"voice/one", "voice/two", "voice/three"});
  CHECK(call.text(std::string(kReply)) == "嗯|t|gen-voice/three|reply|voice");
  CHECK(call.text("SELECT string_agg(generation_id, ' ' ORDER BY generation_id) FROM "
                  "engine.llm_generations") == "gen-voice/three gen-voice/two");
  CHECK(call.text("SELECT concat_ws('|', llm_attempts->0->>'model', llm_attempts->0->>'task', "
                  "llm_attempts->0->>'http_status', jsonb_array_length(llm_attempts), "
                  "COALESCE(gateway_errors::text, 'none')) FROM engine.chat_messages WHERE role = "
                  "'assistant'") == "voice/one|chat_voice|503|1|none");
}

// Once she has begun to speak no other model takes over.
TEST_CASE("voice::a_reply_that_breaks_off", "[db]") {
  VoiceCall call({
      answers_nothing("voice/one", "close"),
      streams("voice/two", {{.text = "我刚"}, {.text = "想"}}, "close"),
  });
  CHECK(call.speak() == Texts{delta("我刚"), delta("想"), done(true, "voice/two")});
  CHECK(call.asked() == Texts{"voice/one", "voice/two"});
  CHECK(call.text(std::string(kReply)) == "我刚想|t|gen-voice/two|reply|voice");
  CHECK(call.text("SELECT jsonb_path_query_array(gateway_errors, '$[*].model')::text FROM "
                  "engine.chat_messages WHERE role = 'assistant'") ==
        R"(["voice/one", "voice/two"])");
}

TEST_CASE("voice::no_model_answers", "[db]") {
  const std::string nothing_stored = "";
  {
    VoiceCall call(
        {fails("voice/one", 503), streams("voice/two", {{.text = ""}}), fails("voice/three", 429)});
    CHECK(call.speak().back() == failed("rate_limited", true,
                                        R"(,"upstream_status":429)"
                                        R"(,"provider_code":"429")"));
    CHECK(call.text(std::string(kReply)) == nothing_stored);
    // The one that answered nothing was paid for.
    CHECK(call.text("SELECT string_agg(generation_id, ' ') FROM engine.llm_generations") ==
          "gen-voice/two");
  }
  {
    // None of them failed, either.
    VoiceCall call({streams("voice/one", {{.text = ""}}), streams("voice/two", {{.text = ""}}),
                    streams("voice/three", {{.text = ""}})});
    CHECK(call.speak().back() == failed("upstream_unavailable", true));
    CHECK(call.text(std::string(kReply)) == nothing_stored);
  }
}

TEST_CASE("voice::what_cannot_be_read_or_stored", "[db]") {
  VoiceCall call({streams("voice/one", {{.text = "好"}})});
  VoiceTurn nobody = call.turn();
  nobody.instance_id = id("00000000-0000-0000-0000-0000000000bf");
  CHECK(call.speak(nobody) ==
        Texts{R"({"type":"error","code":"internal","retryable":false,"message":)"
              R"("persona instance not found","user_message":"服务出现问题，请稍后再试"})"});

  // A reply that cannot be stored has been heard all the same.
  call.run(eros::store::testing::run_script(
      call.pool(),
      "ALTER TABLE engine.chat_messages ADD CONSTRAINT quiet CHECK (content <> '好')"));
  CHECK(call.speak() == Texts{delta("好"), done(false, "voice/one")});
  CHECK(call.logged().contains("voice: assistant persist failed — reply not saved error="));
  CHECK(call.text(std::string(kReply)).empty());

  const VoiceTurn turn = call.turn();
  call.run(eros::store::testing::run_script(
      call.pool(), "ALTER TABLE engine.chat_messages RENAME TO elsewhere"));
  CHECK(call.speak(turn) ==
        Texts{R"({"type":"error","code":"internal","retryable":true,"message":)"
              R"("history read failed","user_message":"服务出现问题，请稍后再试"})"});
  CHECK(call.asked().size() == 1);
}

TEST_CASE("voice::a_call_keeps_what_it_began_with", "[db]") {
  VoiceCall call({streams("voice/one", {{.text = "好"}})}, kKnown,
                 std::string(kVoice) +
                     "[tasks.pde_decision]\nmodel = \"voice/judge\"\nfilter_prompt = \"x\"\n");
  constexpr std::string_view kBody =
      R"({"type":"body_state","user_message_id":"00000000-0000-0000-0000-0000000000e9",)"
      R"("effects":[{"item":"cigarette","quantity":1,"level":3,"phase":"peak",)"
      R"("step":1,"steps":1}],"needs":{"social":"high","emotional":"high","outing":"mid",)"
      R"("indulgence":"mid"}})";
  const Texts first = call.speak();
  REQUIRE(first.size() == 3);
  CHECK(Value::parse(first[0]) == Value::parse(kBody));
  const Value marker = call.json(std::string(kMetadata))["voice_bootstrap"];
  CHECK(marker["insights"] == Value::parse(R"(["职业：设计师"])"));
  CHECK(marker["prev_call"] == "用户：你好\n她：嗨呀");
  CHECK(marker["prev_session_id"] == "00000000-0000-0000-0000-0000000000d7");
  CHECK(marker["story"] == "开场。\n弧线。");
  CHECK(marker["effects"].size() == 1);
  CHECK(marker["needs"]["social"] == "high");
  constexpr std::string_view kBegan =
      "[关于他]\n- 职业：设计师\n\n[你们的故事]\n开场。\n弧线。\n\n[上次通话]\n用户：你好\n"
      "她：嗨呀\n\n[身体状态]\n1 支烟，烟劲很足，正在劲头上\n此刻的需要：想找人说说话；很想被在乎";
  // The pair's text session has the affinity.
  CHECK(call.told(0).starts_with(std::format("p\n\nDIRECTIVE\n\n{}\n\nYou two ", kBegan)));

  call.run(eros::store::testing::run_script(
      call.pool(), "UPDATE engine.human_insights SET occupation = '厨师'; DELETE FROM "
                   "engine.relationship_arcs; DELETE FROM engine.chat_messages WHERE session_id <> "
                   "'00000000-0000-0000-0000-0000000000d2'"));
  CHECK(call.speak(call.turn(core::MemoryScope::Full)) == first);
  CHECK(call.told(1) == call.told(0));
  CHECK(call.json(std::string(kMetadata))["voice_bootstrap"] == marker);
}

// The scope of the first turn decides, and without a judge she has no needs.
TEST_CASE("voice::a_call_that_begins_with_little", "[db]") {
  VoiceCall call({streams("voice/one", {{.text = "好"}})}, kKnown);
  CHECK(call.speak(call.turn(core::MemoryScope::None)).size() == 3);
  const Value marker = call.json(std::string(kMetadata))["voice_bootstrap"];
  CHECK(marker["insights"].empty());
  CHECK(marker["story"].is_null());
  CHECK(marker["needs"].is_null());
  CHECK(marker["prev_call"] == "用户：你好\n她：嗨呀");
}

TEST_CASE("voice::a_snapshot_that_lacks_a_part_is_not_kept", "[db]") {
  VoiceCall call({streams("voice/one", {{.text = "好"}})}, kKnown);
  call.run(eros::store::testing::run_script(
      call.pool(), "ALTER TABLE engine.relationship_arcs RENAME TO elsewhere"));
  CHECK(call.speak().back() == done(false, "voice/one"));
  CHECK(call.told(0).contains("[关于他]\n- 职业：设计师\n\n[上次通话]\n"));
  CHECK(call.logged().contains("voice: bootstrap story read failed error="));
  CHECK_FALSE(call.json(std::string(kMetadata)).contains("voice_bootstrap"));
  // The next turn tries again.
  call.run(eros::store::testing::run_script(
      call.pool(), "ALTER TABLE engine.elsewhere RENAME TO relationship_arcs"));
  CHECK(call.speak().back() == done(false, "voice/one"));
  CHECK(call.told(1).contains("[你们的故事]\n开场。\n弧线。"));
  CHECK(call.json(std::string(kMetadata)).contains("voice_bootstrap"));
}

TEST_CASE("voice::a_snapshot_stored_by_another_turn", "[db]") {
  VoiceCall call({streams("voice/one", {{.text = "好"}})}, kKnown);
  const VoiceTurn turn = call.turn();
  const auto store = [&](std::string_view marker) {
    call.run(eros::store::testing::run_script(
        call.pool(), std::format("UPDATE engine.chat_sessions SET metadata = "
                                 "'{{\"voice_bootstrap\": {}}}' WHERE id = "
                                 "'00000000-0000-0000-0000-0000000000d2'",
                                 marker)));
  };
  store(R"({"insights":["城市：上海"],"created_at":"2026-10-01T00:00:00Z"})");
  const std::string stored = call.text(std::string(kMetadata));
  CHECK(call.speak(turn) == Texts{delta("好"), done(false, "voice/one")});
  CHECK(call.told(0).starts_with("p\n\nDIRECTIVE\n\n[关于他]\n- 城市：上海\n\nYou two "));
  CHECK(call.text(std::string(kMetadata)) == stored);

  // One that cannot be read gives way to what the turn has read itself, and stays.
  store("7");
  CHECK(call.speak(turn).size() == 3);
  CHECK(call.told(1).contains("职业：设计师"));
  CHECK(call.logged().contains("winner's stored snapshot unreadable"));
  // To a later turn it says nothing at all.
  CHECK(call.speak().size() == 2);
  CHECK(call.told(2).starts_with("p\n\nDIRECTIVE\n\nYou two "));
  CHECK(call.json(std::string(kMetadata))["voice_bootstrap"] == 7);
}

namespace {

constexpr std::string_view kMemories = R"(
INSERT INTO engine.companion_memories (session_id, user_id, instance_id, content, embedding, category)
VALUES ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1', NULL,
        '喜欢在东京散步', array_fill(0.1::real, ARRAY[512])::vector, 'preference'),
       ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1',
        '00000000-0000-0000-0000-0000000000b1', '上次约好一起去东京',
        array_fill(0.1::real, ARRAY[512])::vector, NULL);
INSERT INTO engine.companion_affinity
  (session_id, user_id, instance_id, warmth, trust, intrigue, intimacy, patience, tension)
VALUES ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1',
        '00000000-0000-0000-0000-0000000000b1', 0.7, 0.7, 0.7, 0.7, 0.5, 0.7);
)";

std::string recalling() {
  std::string out(kVoice);
  out.replace(out.find("recall = false"), 14, "recall = true");
  return out;
}

} // namespace

TEST_CASE("voice::a_turn_recalls", "[db]") {
  VoiceCall call({streams("voice/one", {{.text = "好"}})}, kMemories, recalling());
  const auto embeddings = [&call] {
    std::size_t count = 0;
    for (const Value& request : call.provider().requests()) {
      count += request["path"] == "/v1/embeddings" ? 1 : 0;
    }
    return count;
  };
  VoiceTurn turn = call.turn(core::MemoryScope::Full);
  CHECK(call.speak(turn).back() == done(false, "voice/one"));
  CHECK(embeddings() == 1);
  const std::string prompt = call.told(0);
  CAPTURE(prompt);
  CHECK(prompt.ends_with(
      "\n\n[user_profile]\n[偏好]\n- 喜欢在东京散步\n\n[shared_memories]\n- 上次约好一起去东京"));

  // A word or two, or a scope with no memory, embeds nothing.
  turn.content = "嗯嗯，好～";
  CHECK(call.speak(turn).size() == 2);
  turn = call.turn(core::MemoryScope::None);
  CHECK(call.speak(turn).size() == 2);
  turn = call.turn(core::MemoryScope::InsightsOnly);
  CHECK(call.speak(turn).size() == 2);
  CHECK(embeddings() == 1);
  CHECK_FALSE(call.told(3).contains("[shared_memories]"));

  // Someone she hardly knows is not told what else she knows of him.
  call.run(eros::store::testing::run_script(call.pool(), "DELETE FROM engine.companion_affinity"));
  CHECK(call.speak(call.turn()).size() == 2);
  CHECK(call.told(4) == "p\n\nDIRECTIVE\n\n[shared_memories]\n- 上次约好一起去东京");
}

TEST_CASE("voice::a_recall_that_takes_too_long", "[db]") {
  Value stalled;
  stalled["match"]["path"] = "/v1/embeddings";
  stalled["respond"]["chunks"] = Value::array();
  stalled["respond"]["end"] = "stall";
  VoiceCall call({stalled, streams("voice/one", {{.text = "好"}})}, kMemories, recalling());
  VoiceTurn turn = call.turn();
  turn.recall_budget = pipeline::VOICE_RECALL_BUDGET;
  const auto began = std::chrono::steady_clock::now();
  CHECK(call.speak(turn) == Texts{delta("好"), done(false, "voice/one")});
  CHECK(std::chrono::steady_clock::now() - began < 5s);
  CHECK_FALSE(call.told(0).contains("[shared_memories]"));
  const std::string logged = call.logged();
  CHECK(logged.contains("voice: per-turn recall exceeded its budget"));
  CHECK_FALSE(logged.contains("embed_query failed"));
}

// Upstream drops the stream wherever it stands.
TEST_CASE("voice::a_client_that_leaves_while_the_reply_is_stored", "[db]") {
  VoiceCall call({streams("voice/one", {{.text = "好"}})},
                 slow_write("INSERT", "engine.chat_messages", "NEW.role = 'assistant'"));
  Texts frames;
  call.check_cancelled_in_write(call.task(call.turn(), &frames));
  CHECK(frames == Texts{delta("好")});
  CHECK(call.text(std::string(kReply)).empty());
}

namespace {

constexpr std::string_view kSession = "00000000-0000-0000-0000-0000000000d2";
constexpr std::string_view kStranger = "00000000-0000-0000-0000-0000000000c2";

std::string client_msg_id(int n) { return std::format("client-message-{:011}", n); }

std::string saying(std::string_view content, int n, std::string_view more = "") {
  return std::format(R"({{"content":"{}","client_msg_id":"{}"{}}})", content, client_msg_id(n),
                     more);
}
std::string hearing(std::string_view spoken, int n) {
  return std::format(R"({{"client_msg_id":"{}","spoken_text":"{}"}})", client_msg_id(n), spoken);
}

std::string refusal(std::string_view code, std::string_view message, std::string_view shown) {
  return std::format(R"({{"code":"{}","message":"{}","user_message":"{}"}})", code, message, shown);
}

// The events of a stream, their ids masked.
Texts frames_of(std::string_view stream) {
  Texts out;
  while (!stream.empty()) {
    const std::size_t end = stream.find("\n\n");
    REQUIRE(end != std::string_view::npos);
    if (stream.starts_with("data: ")) {
      out.push_back(masked(std::string(stream.substr(6, end - 6))));
    }
    stream.remove_prefix(end + 2);
  }
  return out;
}

// The two routes over a seeded database and a fake provider.
class VoiceLine {
public:
  explicit VoiceLine(const std::vector<Value>& rules, std::string_view sql = "",
                     std::string_view config = kVoice,
                     const std::shared_ptr<const Env>& env = std::make_shared<Env>())
      : provider_(script(rules)),
        server_(
            [&](eros::store::Pool pool) {
              auto state =
                  eros::server::testing::provider_state(std::move(pool), provider_, config, env);
              slots_ = state.stream_slots;
              return state;
            },
            sql) {}

  // A request on a connection of its own, whose answer the caller reads.
  [[nodiscard]] std::unique_ptr<Client> send(std::string_view what, std::string_view body,
                                             std::string_view session = kSession,
                                             const core::Uuid& user = turn_user()) const {
    auto client = std::make_unique<Client>(server_.http().port());
    client->send(eros::server::testing::post_json(
        std::format("/comp/voice/{}/turn/{}", session, what), user, body));
    return client;
  }
  // The frames of a whole turn.
  [[nodiscard]] Texts say(std::string_view content, int n, std::string_view more = "") const {
    const auto client = send("stream", saying(content, n, more));
    CHECK(client->read_head().contains("content-type: text/event-stream\r\n"));
    return frames_of(eros::server::testing::dechunk(client->read_chunked()));
  }
  // The answer to a request that streams nothing.
  [[nodiscard]] Reply ask(std::string_view what, std::string_view body,
                          std::string_view session = kSession,
                          const core::Uuid& user = turn_user()) const {
    auto answer = eros::server::testing::read_answer(*send(what, body, session, user));
    return {.status = static_cast<unsigned>(std::stoul(answer.head.substr(9, 3))),
            .head = std::move(answer.head),
            .body = std::move(answer.body)};
  }
  // The id the interruption of message `n` answers; empty for `null`.
  [[nodiscard]] std::string interrupt(std::string_view spoken, int n) const {
    const Reply reply = ask("interrupt", hearing(spoken, n));
    CHECK(reply.status == 200);
    CHECK(reply.json().size() == 1);
    const Value message_id = reply.json()["message_id"];
    return message_id.is_null() ? "" : message_id.get<std::string>();
  }

  // Whether the user comes to hold no slot within ten seconds.
  [[nodiscard]] bool slots_free() const {
    for (int i = 0; i < 400; ++i) {
      if (slots_->try_acquire(turn_user(), 1)) {
        return true;
      }
      std::this_thread::sleep_for(25ms);
    }
    return false;
  }

  // What `sql` gives, once it is `expected` or ten seconds have passed.
  std::string in_time(const std::string& sql, std::string_view expected) {
    std::string found = text(sql);
    for (int i = 0; i < 400 && found != expected; ++i) {
      std::this_thread::sleep_for(25ms);
      found = text(sql);
    }
    return found;
  }

  std::string text(std::string sql) { return server_.text(std::move(sql)); }
  std::string replies() { return text(std::string(kReply)); }
  [[nodiscard]] std::vector<Value> asked() const { return provider_.requests(); }
  [[nodiscard]] const std::shared_ptr<eros::server::StreamSlots>& slots() const { return slots_; }

private:
  eros::llm::testing::FakeProvider provider_;
  std::shared_ptr<eros::server::StreamSlots> slots_;
  RouteServer server_;
};

// `model` says `first`, and `second` after `delay_ms` more.
Value halting(std::string_view model, std::string_view first, std::string_view second,
              int delay_ms) {
  Value rule = streams(model, {{.text = std::string(first)}, {.text = std::string(second)}});
  rule["respond"]["chunks"][1]["delay_ms"] = delay_ms;
  return rule;
}

// The user's rows and their marks, oldest first.
constexpr std::string_view kUserRows =
    "SELECT string_agg(content || CASE WHEN COALESCE(metadata, '{}') ? 'voice_interrupt' THEN "
    "'|cut' ELSE '' END, ';' ORDER BY sent_at) FROM engine.chat_messages WHERE role = 'user'";

} // namespace

TEST_CASE("voice::what_the_turn_route_refuses", "[db]") {
  // An instance of a card, one without an instance, and an archived instance.
  const std::string sql =
      "INSERT INTO engine.persona_instances (id, owner_uid, byoc_key) VALUES "
      "('00000000-0000-0000-0000-0000000000b5', '00000000-0000-0000-0000-0000000000c1', "
      "decode(repeat('07', 32), 'hex')); "
      "INSERT INTO engine.persona_genomes (id, name, system_prompt) VALUES "
      "('00000000-0000-0000-0000-0000000000a6', 'n', 'p'); "
      "INSERT INTO engine.persona_instances (id, genome_id, owner_uid, status) VALUES "
      "('00000000-0000-0000-0000-0000000000b6', '00000000-0000-0000-0000-0000000000a6', "
      "'00000000-0000-0000-0000-0000000000c1', 'archived'); "
      "INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES "
      "('00000000-0000-0000-0000-0000000000d5', '00000000-0000-0000-0000-0000000000c1', "
      "'00000000-0000-0000-0000-0000000000b5', 'voice'), "
      "('00000000-0000-0000-0000-0000000000d6', '00000000-0000-0000-0000-0000000000c1', "
      "'00000000-0000-0000-0000-0000000000b6', 'voice'), "
      "('00000000-0000-0000-0000-0000000000d9', '00000000-0000-0000-0000-0000000000c1', "
      "NULL, 'voice');";
  constexpr std::string_view kUnknown = "00000000-0000-0000-0000-0000000000df";
  constexpr std::string_view kText = "00000000-0000-0000-0000-0000000000d1";
  {
    VoiceLine off({}, sql, "[tasks.chat_companion]\nmodel = \"m\"\n");
    // The text before the id, the body before the session, the session before the task, and the
    // task before the instance.
    Reply reply = off.ask("stream", R"({"content":"","client_msg_id":""})", kUnknown);
    CHECK(reply.status == 422);
    CHECK(reply.body == refusal("unprocessable", "content must not be empty", "请输入一条消息"));
    std::string longest;
    for (int i = 0; i < 4096; ++i) {
      longest += "字";
    }
    reply = off.ask("stream", saying(longest + "字", 1), kUnknown);
    CHECK(reply.status == 422);
    CHECK(reply.body == refusal("unprocessable", "content too long", "消息过长，请缩短后重试"));
    CHECK(off.ask("stream", saying(longest, 1), kUnknown).status == 404);
    for (const std::string_view bad :
         {"short", "client message 000000000001", "client-message-0000000000é",
          "client-message-0000000000000000000001"}) {
      reply = off.ask("stream", std::format(R"({{"content":" ","client_msg_id":"{}"}})", bad),
                      kUnknown);
      CHECK(reply.status == 400);
      CHECK(reply.body == refusal("invalid_payload", "client_msg_id invalid", "请求无效"));
    }
    const std::string body = saying("你好", 1);
    reply = off.ask("stream", body, kUnknown);
    CHECK(reply.status == 404);
    CHECK(reply.body == refusal("session_not_found", "session not found", "会话不存在"));
    reply = off.ask("stream", body, kText, id(kStranger));
    CHECK(reply.status == 403);
    CHECK(reply.body ==
          refusal("session_forbidden", "session not owned by JWT user", "无权访问该会话"));
    reply = off.ask("stream", body, kText);
    CHECK(reply.status == 409);
    CHECK(reply.body ==
          refusal("wrong_channel", "session is not a voice-channel session", "该会话不是语音会话"));
    reply = off.ask("stream", body, "00000000-0000-0000-0000-0000000000d9");
    CHECK(reply.status == 500);
    CHECK(reply.body ==
          refusal("internal", "session has no instance_id", "服务出现问题，请稍后再试"));
    reply = off.ask("stream", body, "00000000-0000-0000-0000-0000000000d5");
    CHECK(reply.status == 501);
    CHECK(reply.body == refusal("voice_disabled", "voice is not configured on this deployment",
                                "该服务未启用语音"));
  }
  VoiceLine line({}, sql);
  const std::array held{line.slots()->try_acquire(turn_user(), 3),
                        line.slots()->try_acquire(turn_user(), 3),
                        line.slots()->try_acquire(turn_user(), 3)};
  // The instance before the slot.
  Reply reply = line.ask("stream", saying("你好", 1), "00000000-0000-0000-0000-0000000000d5");
  CHECK(reply.status == 400);
  CHECK(reply.body ==
        refusal("byoc_unsupported", "voice turns does not serve a BYOC instance", "请求无效"));
  CHECK(line.ask("stream", saying("你好", 1), "00000000-0000-0000-0000-0000000000d6").status ==
        404);
  reply = line.ask("stream", saying("你好", 1));
  CHECK(reply.status == 429);
  CHECK(reply.body ==
        refusal("rate_limited", "per-user stream cap reached", "请求过多，请稍后再试"));

  const auto rejected = [&](std::string_view body, std::string_view reason) {
    const Reply answer = line.ask("stream", body);
    CHECK(answer.status == 422);
    CAPTURE(answer.body);
    CHECK(answer.body.contains(reason));
  };
  rejected(R"({"client_msg_id":"x"})", "missing field `content`");
  rejected(R"({"content":"x"})", "missing field `client_msg_id`");
  rejected(saying("x", 1, R"(,"memory_scope":"all")"), "memory_scope: unknown variant `all`");
  rejected(saying("x", 1, R"(,"affinity_scope":"warm")"),
           "did not match any variant of untagged enum AffinityScopeDto");

  CHECK(line.asked().empty());
  CHECK(line.text("SELECT count(*)::text FROM engine.chat_messages") == "0");
}

TEST_CASE("voice::a_turn_over_http", "[db]") {
  auto env = std::make_shared<Env>();
  env->openrouter_usage_hidden_keys = {"prompt_tokens"};
  VoiceLine line({streams("voice/one", {{.text = "好"}, {.text = "啊"}})}, "", kVoice, env);
  const Texts whole{delta("好"), delta("啊"),
                    done(false, "voice/one", R"({"completion_tokens":1,"total_tokens":2})")};
  CHECK(line.say("你好", 1) == whole);
  // A null is a field left out.
  CHECK(line.say("再说", 2, R"(,"memory_scope":null,"affinity_scope":null)") == whole);
  CHECK(line.say("一次", 3, R"(,"memory_scope":"none","affinity_scope":["trust"],"later":1)") ==
        whole);
  CHECK(line.text("SELECT string_agg(concat_ws('|', content, channel, client_msg_id, "
                  "COALESCE(metadata::text, 'NULL')), ';' ORDER BY sent_at) FROM "
                  "engine.chat_messages WHERE role = 'user'") ==
        "你好|voice|client-message-00000000001|NULL;再说|voice|client-message-00000000002|NULL;"
        "一次|voice|client-message-00000000003|"
        R"({"memory_scope_raw": "none", "affinity_scope_raw": ["trust"]})");
  CHECK(line.text("SELECT concat_ws('|', metadata->>'memory_scope', "
                  "metadata->'affinity_scope'->>'trust', metadata->'affinity_scope'->>'warmth') "
                  "FROM engine.chat_messages WHERE role = 'assistant' ORDER BY sent_at DESC LIMIT "
                  "1") == "none|true|false");
  // The table keeps the whole usage.
  CHECK(line.text("SELECT bool_and(usage ? 'prompt_tokens')::text FROM engine.llm_generations") ==
        "true");
  // Each new turn counts towards the scan.
  constexpr std::string_view kPending =
      "SELECT COALESCE(max(pending_turns), 0)::text FROM engine.relationship_scan_state";
  CHECK(line.in_time(std::string(kPending), "3") == "3");
  CHECK(line.slots_free());
}

TEST_CASE("voice::turns_that_do_not_count", "[db]") {
  auto env = std::make_shared<Env>();
  env->dreaming_voice_disabled = true;
  VoiceLine line({streams("voice/one", {{.text = "好"}})}, "", kVoice, env);
  CHECK(line.say("你好", 1).size() == 2);
  std::this_thread::sleep_for(300ms);
  CHECK(line.text("SELECT count(*)::text FROM engine.relationship_scan_state") == "0");
}

// The message is answered again only when nothing came of it, and then from the stored text.
TEST_CASE("voice::a_message_sent_again", "[db]") {
  Value once = fails("voice/one", 503);
  once["times"] = 1;
  VoiceLine line({once, answers_nothing("voice/two", "close"),
                  answers_nothing("voice/three", "close"), streams("voice/one", {{.text = "好"}})},
                 "INSERT INTO engine.chat_messages (session_id, role, content, client_msg_id) "
                 "VALUES ('00000000-0000-0000-0000-0000000000d2', 'user', 'typed', "
                 "'client-message-00000000009');");
  const std::string in_use =
      refusal("duplicate", "duplicate client_msg_id for this session", "这条消息已在处理");
  const Texts lost = line.say("第一次", 1);
  REQUIRE(lost.size() == 1);
  CHECK(lost[0].starts_with(R"({"type":"error","code":"upstream_unavailable","retryable":true)"));
  CHECK(line.replies().empty());

  CHECK(line.say("第二次", 1) == Texts{delta("好"), done(false, "voice/one")});
  CHECK(line.asked().back()["body"]["messages"].back()["content"] == "第一次");
  CHECK(line.text(std::string(kUserRows)) == "typed;第一次");
  CHECK(line.replies() == "好|f|gen-voice/one|reply|voice");

  const std::size_t asked = line.asked().size();
  Reply again = line.ask("stream", saying("第一次", 1));
  CHECK(again.status == 409);
  CHECK(again.body == in_use);
  // The id of a text message in the same session.
  again = line.ask("stream", saying("typed", 9));
  CHECK(again.status == 409);
  CHECK(again.body == in_use);
  CHECK(line.asked().size() == asked);
  CHECK(line.slots_free());
  CHECK(line.text("SELECT pending_turns::text FROM engine.relationship_scan_state") == "1");
}

// The client's leaving stops the model, frees the slot and leaves the user's row alone.
TEST_CASE("voice::a_client_that_leaves", "[db]") {
  Value stalls = streams("voice/one", {{.text = "我刚"}}, "stall");
  stalls["times"] = 1;
  VoiceLine line({stalls, streams("voice/one", {{.text = "好"}})});
  auto client = line.send("stream", saying("你好", 1));
  client->read_until("我刚");
  CHECK_FALSE(line.slots()->try_acquire(turn_user(), 1).has_value());
  client->close();
  CHECK(line.slots_free());
  CHECK(line.replies().empty());
  CHECK(line.text("SELECT count(*)::text FROM engine.llm_generations") == "0");
  CHECK(line.text(std::string(kUserRows)) == "你好");
  CHECK(line.asked().size() == 1);
  // The same message is answered anew.
  CHECK(line.say("你好", 1) == Texts{delta("好"), done(false, "voice/one")});
}

TEST_CASE("voice::an_interruption_after_the_reply", "[db]") {
  VoiceLine line({streams("voice/one", {{.text = "整句话"}})});
  REQUIRE(line.say("一", 1).size() == 2);
  const std::string reply =
      line.text("SELECT id::text FROM engine.chat_messages WHERE role = 'assistant'");
  // Nothing was played: the reply is only marked.
  const std::string named = line.interrupt("", 1);
  CHECK(named == pipeline::ulid_string(id(reply)));
  CHECK(line.replies() == "整句话|f|gen-voice/one|reply|voice");
  CHECK(line.text(std::string(kUserRows)) == "一|cut");
  CHECK(line.interrupt("整句", 1) == named);
  CHECK(line.interrupt("整句", 1) == named);
  CHECK(line.replies() == "整句|t|gen-voice/one|reply|voice");
  CHECK(line.ask("stream", saying("一", 1)).status == 409);

  REQUIRE(line.say("二", 2).size() == 2);
  const Reply stale = line.ask("interrupt", hearing("改写", 1));
  CHECK(stale.status == 409);
  CHECK(stale.body == refusal("not_latest_turn",
                              "only the session's latest turn can be interrupted", "该回合已结束"));
  CHECK(line.replies() == "整句|t|gen-voice/one|reply|voice;整句话|f|gen-voice/one|reply|voice");
}

// The client cuts in and leaves the stream: the interruption writes what was heard.
TEST_CASE("voice::an_interruption_without_a_reply", "[db]") {
  VoiceLine line({streams("voice/one", {{.text = "我刚"}}, "stall")});
  for (const int n : {1, 2}) {
    auto client = line.send("stream", saying("你好", n));
    client->read_until("我刚");
    client->close();
    REQUIRE(line.slots_free());
    if (n == 1) {
      CHECK(line.interrupt("", n).empty());
      CHECK(line.replies().empty());
    } else {
      CHECK(line.interrupt("我", n).size() == 26);
      CHECK(line.replies() == "我|t|-|reply|voice");
    }
    // It was cut on purpose, so there is nothing to make good.
    CHECK(line.ask("stream", saying("你好", n)).status == 409);
  }
  CHECK(line.text(std::string(kUserRows)) == "你好|cut;你好|cut");
}

// The client cuts in and goes on reading: the interruption comes first, and the reply after it.
TEST_CASE("voice::an_interruption_while_she_speaks", "[db]") {
  VoiceLine line({halting("voice/one", "我刚", "想说", 1500)});
  const Texts whole{delta("我刚"), delta("想说"), done(false, "voice/one")};
  const auto rest_of = [&](const std::unique_ptr<Client>& client) {
    std::string stream = client->read_chunked();
    return frames_of(eros::server::testing::dechunk(stream));
  };
  const auto speaking = [&](int n, std::string_view heard) {
    auto client = line.send("stream", saying("你好", n));
    client->read_head();
    std::string named;
    std::thread cuts_in([&] {
      line.in_time("SELECT count(*)::text FROM engine.chat_messages WHERE client_msg_id = '" +
                       client_msg_id(n) + "'",
                   "1");
      named = line.interrupt(heard, n);
    });
    cuts_in.join();
    CHECK(line.replies() == (heard.empty() ? "" : std::format("{}|t|-|reply|voice", heard)));
    CHECK(rest_of(client) == whole);
    return named;
  };
  // Nothing was heard, so nothing is stored of the reply either.
  CHECK(speaking(1, "").empty());
  CHECK(line.replies().empty());
  // What was heard stays. The row takes the generation that made it.
  CHECK(speaking(2, "我").size() == 26);
  CHECK(line.replies() == "我|t|gen-voice/one|reply|voice");
  CHECK(line.ask("stream", saying("你好", 2)).status == 409);
}

// The interruption waits for the reply's own transaction, and then has the last word.
TEST_CASE("voice::an_interruption_while_the_reply_is_written", "[db]") {
  VoiceLine line({streams("voice/one", {{.text = "整句话"}})},
                 slow_write("INSERT", "engine.chat_messages",
                            "NEW.role = 'assistant' AND NEW.content = '整句话'"));
  const auto client = line.send("stream", saying("你好", 1));
  client->read_until("整句话");
  REQUIRE(line.in_time("SELECT count(*)::text FROM pg_stat_activity WHERE datname = "
                       "current_database() AND wait_event = 'PgSleep'",
                       "1") == "1");
  CHECK(line.replies().empty());
  const std::string named = line.interrupt("整", 1);
  client->read_until("\r\n0\r\n\r\n");
  CHECK(line.replies() == "整|t|gen-voice/one|reply|voice");
  CHECK(named == pipeline::ulid_string(id(line.text(
                     "SELECT id::text FROM engine.chat_messages WHERE role = 'assistant'"))));
}

TEST_CASE("voice::what_the_interrupt_route_refuses", "[db]") {
  // It asks no model, and works without the task.
  VoiceLine line({}, kSaid, "[tasks.chat_companion]\nmodel = \"m\"\n");
  std::string too_long;
  for (int i = 0; i < 4097; ++i) {
    too_long += "字";
  }
  Reply reply =
      line.ask("interrupt", std::format(R"({{"client_msg_id":"","spoken_text":"{}"}})", too_long));
  CHECK(reply.status == 422);
  CHECK(reply.body == refusal("unprocessable", "spoken_text too long", "请求无效"));
  reply = line.ask("interrupt", R"({"client_msg_id":"","spoken_text":""})");
  CHECK(reply.status == 400);
  CHECK(reply.body == refusal("invalid_payload", "client_msg_id invalid", "请求无效"));
  reply = line.ask("interrupt", R"({"client_msg_id":"x"})");
  CHECK(reply.status == 422);
  CHECK(reply.body.contains("missing field `spoken_text`"));

  const std::string body = hearing("我", 1);
  CHECK(line.ask("interrupt", body, "00000000-0000-0000-0000-0000000000df").status == 404);
  CHECK(line.ask("interrupt", body, kSession, id(kStranger)).status == 403);
  CHECK(line.ask("interrupt", body, "00000000-0000-0000-0000-0000000000d1").status == 409);
  reply = line.ask("interrupt", hearing("我", 5));
  CHECK(reply.status == 404);
  CHECK(reply.body ==
        refusal("turn_not_found", "no such client_msg_id in this session", "该消息不存在"));
  CHECK(line.replies().empty());
  CHECK(line.interrupt("我", 1).size() == 26);
  CHECK(line.replies() == "我|t|-|reply|voice");
}
