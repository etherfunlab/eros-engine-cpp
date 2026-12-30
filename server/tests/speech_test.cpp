// SPDX-License-Identifier: MIT
// Speech markup: what the model is told of a line, what a request may name, both ways to answer,
// and that nothing but the generations is written.
#include "pipeline/speech.hpp"

#include "config/env.hpp"
#include "pipeline/frames.hpp"
#include "support/filter_turn.hpp"
#include "support/provider_server.hpp"
#include "support/repo_test.hpp"
#include "support/route_server.hpp"

#include "eros/core/json.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace core = eros::core;
namespace model_config = eros::llm::model_config;
namespace pipeline = eros::server::pipeline;
using core::Value;
using eros::server::config::Env;
using eros::server::testing::events_of;
using eros::server::testing::fails;
using eros::server::testing::FilterTurn;
using eros::server::testing::ProviderServer;
using eros::server::testing::Reply;
using eros::server::testing::script;
using eros::server::testing::streams;
using eros::server::testing::turn_session;
using eros::server::testing::turn_user;
using eros::store::testing::id;
using pipeline::build_speech_messages;
using pipeline::EarlierLine;
using pipeline::ProtocolFrame;
using pipeline::row_scope;
using pipeline::SpeechInput;
using pipeline::tone_sentence;
using Texts = std::vector<std::string>;

constexpr std::string_view kPath =
    "/comp/chat/00000000-0000-0000-0000-0000000000d1/messages/speech";
constexpr std::string_view kSpeech = R"(
[tasks.chat_speech]
model = "say/one"
fallback = ["say/two"]
max_tokens = 400
temperature = 0.4
)";
constexpr std::string_view kEmotional =
    "She said this in the grip of a feeling, unguarded: let it show in the delivery.";
constexpr std::string_view kAcceptsStream = "accept: application/json, text/event-stream;q=0.5\r\n";
constexpr std::string_view kUsage = R"({"completion_tokens":1,"prompt_tokens":1,"total_tokens":2})";

std::string uuid_text(int n) { return std::format("00000000-0000-0000-0000-{:012x}", n); }

// A row of `session`, `n` its id and its minute.
std::string row(int n, std::string_view role, std::string_view content,
                std::string_view metadata = "NULL",
                std::string_view session = "00000000-0000-0000-0000-0000000000d1") {
  return std::format("INSERT INTO engine.chat_messages (id, session_id, role, content, metadata, "
                     "sent_at) VALUES ('{}', '{}', '{}', '{}', {}, timestamptz "
                     "'2026-12-01T10:00:00Z' + make_interval(mins => {}));\n",
                     uuid_text(n), session, role, content, metadata, n);
}

std::string naming(const std::vector<int>& messages, std::string_view more = "") {
  std::string ids;
  for (const int n : messages) {
    ids += std::format("{}\"{}\"", ids.empty() ? "" : ",", uuid_text(n));
  }
  return std::format(R"({{"message_ids":[{}]{}}})", ids, more);
}

// `rule`, for the request that prepares `line` and no other.
Value preparing(std::string_view line, Value rule) {
  rule["match"]["body_contains"] = std::format("The line to prepare:\\n{}\"", line);
  return rule;
}

std::string pre_error(std::string_view code, std::string_view message, std::string_view shown) {
  return std::format(R"({{"code":"{}","message":"{}","user_message":"{}"}})", code, message, shown);
}

std::string item_error(int n, std::string_view code, std::string_view message) {
  return std::format(R"({{"message_id":"{}","error":{{"code":"{}","message":"{}"}}}})",
                     uuid_text(n), code, message);
}

// The rows a request must not change.
constexpr std::string_view kKept =
    "SELECT concat((SELECT jsonb_agg(m ORDER BY id) FROM engine.chat_messages m), "
    "(SELECT jsonb_agg(a) FROM engine.companion_affinity a), "
    "(SELECT jsonb_agg(s ORDER BY id) FROM engine.chat_sessions s))";

} // namespace

TEST_CASE("speech::the_tone_sentences") {
  CHECK(tone_sentence("emotional") == kEmotional);
  CHECK(tone_sentence("erotic") ==
        std::string(kEmotional) + " She wants the other person: soft, slow, close, alluring.");
  CHECK(tone_sentence("focused") == "She said this with her mind on her work: brisk, even, brief.");
  CHECK(tone_sentence("mean") ==
        "She said this while angry at the other person: cold, clipped, with an edge.");
  CHECK(tone_sentence("drowsy") == "She said this just after waking up: sleepy, slow, soft.");
  for (const std::string_view none : {"default", "cheerful", "", "Emotional"}) {
    CHECK(tone_sentence(none) == std::nullopt);
  }
  CHECK(tone_sentence(std::nullopt) == std::nullopt);
}

TEST_CASE("speech::the_scope_of_a_row") {
  const auto scope = [](std::string_view metadata) { return row_scope(Value::parse(metadata)); };
  CHECK(row_scope(std::nullopt) == core::AffinityScope{});
  for (const std::string_view bad : {
           "{}",
           R"({"affinity_scope":7})",
           R"({"affinity_scope":null})",
           "[]",
           "3",
           R"({"affinity_scope":{"warmth":true}})",
       }) {
    CHECK(scope(bad) == core::AffinityScope{});
  }
  CHECK(scope(R"({"affinity_scope":{"warmth":true,"trust":true,"intrigue":true,"intimacy":true,)"
              R"("patience":true,"tension":true}})") == core::AffinityScope::full());
  CHECK(scope(R"({"affinity_scope":[true,true,true,true,true,true]})") ==
        core::AffinityScope::full());
}

TEST_CASE("speech::the_two_messages") {
  SpeechInput in{.persona_head = "HEAD", .base = "BASE", .line = "你怎么才来😊"};
  auto messages = build_speech_messages(in);
  REQUIRE(messages.size() == 2);
  CHECK(messages[0].role == "system");
  CHECK(messages[1].role == "user");
  const std::string verbatim =
      std::format("HEAD\n\nBASE\n\n{}\n\n{}", model_config::SPEECH_MODE_VERBATIM,
                  model_config::SPEECH_TAGS_GUIDANCE);
  CHECK(messages[0].content == verbatim);
  CHECK(messages[1].content == "The line to prepare:\n你怎么才来😊");

  // Rows of white space are left out, and the block with them when there is no other.
  in.earlier = {{.role = "user", .content = " \n　"}};
  CHECK(build_speech_messages(in)[1].content == messages[1].content);
  in.earlier = {
      {.role = "user", .content = "在吗"},
      {.role = "user", .content = "  "},
      {.role = "assistant", .content = " 在呀 "},
  };
  in.rewrite = true;
  in.tone = "erotic";
  in.relationship = "RELATIONSHIP";
  messages = build_speech_messages(in);
  CHECK(messages[0].content ==
        std::format("HEAD\n\nBASE\n\n{}\n\n{}\n\n{} She wants the other person: soft, slow, close, "
                    "alluring.\n\nRELATIONSHIP",
                    model_config::SPEECH_MODE_REWRITE, model_config::SPEECH_TAGS_GUIDANCE,
                    kEmotional));
  CHECK(messages[1].content == "Earlier lines (context only):\nUser: 在吗\nHer:  在呀 \n\n"
                               "The line to prepare:\n你怎么才来😊");
}

TEST_CASE("speech::what_a_request_may_name", "[db]") {
  const ProviderServer server(script({}), kSpeech);
  const auto post = [&](std::string_view body) { return server.post(kPath, turn_user(), body); };
  const std::string refused =
      pre_error("unprocessable", "message_ids must name 1 to 8 distinct messages", "请求无效");
  for (const std::string& body :
       {naming({}), naming({1, 2, 3, 4, 5, 6, 7, 8, 9}), naming({1, 2, 1})}) {
    const Reply reply = post(body);
    CHECK(reply.status == 422);
    CHECK(reply.body == refused);
  }
  const Reply eight = post(naming({1, 2, 3, 4, 5, 6, 7, 8}));
  CHECK(eight.status == 200);
  CHECK(eight.json()["items"].size() == 8);

  const auto rejected = [&](std::string_view body, std::string_view reason) {
    const Reply reply = post(body);
    CHECK(reply.status == 422);
    CHECK(reply.body.contains(reason));
  };
  rejected("{}", "missing field `message_ids`");
  rejected(R"({"message_ids":["x"]})", "message_ids[0]: UUID parsing failed");
  rejected(R"({"message_ids":null})", "message_ids: invalid type: null, expected a sequence");
  rejected(naming({1}, R"(,"stream":null)"), "stream: invalid type: null, expected a boolean");
  CHECK(server.asked().empty());
}

// Which of two faults is the one that is told.
TEST_CASE("speech::the_order_of_refusals", "[db]") {
  const std::string byoc_session = uuid_text(0xd5);
  const std::string sql = std::format(
      "INSERT INTO engine.persona_instances (id, owner_uid, byoc_key) VALUES "
      "('{0}', '{1}', decode(repeat('07', 32), 'hex')); INSERT INTO engine.chat_sessions "
      "(id, user_id, instance_id, channel) VALUES ('{2}', '{1}', '{0}', 'text');",
      uuid_text(0xb5), turn_user().to_string(), byoc_session);
  const auto path = [](std::string_view session) {
    return std::format("/comp/chat/{}/messages/speech", session);
  };
  const std::string body = naming({1});
  {
    const ProviderServer off(script({}), "[tasks.chat_companion]\nmodel = \"m\"\n", sql);
    // The body before the session, the session before the task, the task before the instance.
    CHECK(off.post(path(uuid_text(0xdd)), turn_user(), naming({})).status == 422);
    CHECK(off.post(path(uuid_text(0xdd)), turn_user(), body).status == 404);
    CHECK(off.post(path(uuid_text(0xd2)), turn_user(), body).status == 409);
    CHECK(off.post(kPath, id("00000000-0000-0000-0000-0000000000c2"), body).status == 403);
    const Reply disabled = off.post(path(byoc_session), turn_user(), body);
    CHECK(disabled.status == 501);
    CHECK(disabled.body == pre_error("speech_disabled",
                                     "speech markup is not configured on this deployment",
                                     "该服务未启用语音朗读"));
  }
  const ProviderServer server(script({}), kSpeech, sql);
  const auto one = server.slots()->try_acquire(turn_user(), 3);
  const auto two = server.slots()->try_acquire(turn_user(), 3);
  const auto three = server.slots()->try_acquire(turn_user(), 3);
  // The instance before the slot.
  const Reply sealed = server.post(path(byoc_session), turn_user(), body);
  CHECK(sealed.status == 400);
  CHECK(sealed.body ==
        pre_error("byoc_unsupported", "speech markup does not serve a BYOC instance", "请求无效"));
  const Reply full = server.post(kPath, turn_user(), body, kAcceptsStream);
  CHECK(full.status == 429);
  CHECK(full.body ==
        pre_error("rate_limited", "per-user stream cap reached", "请求过多，请稍后再试"));
  CHECK(server.asked().empty());
}

TEST_CASE("speech::the_whole_answer", "[db]") {
  auto env = std::make_shared<Env>();
  env->openrouter_usage_hidden_keys = {"prompt_tokens"};
  ProviderServer server(
      script({
          preparing("ONE", streams("say/one",
                                   {{.text = " \n"}, {.text = " [sighs]"}, {.text = " ONE \n"}})),
          // White space alone is no answer; the next model's stream is cut short.
          preparing("TWO", streams("say/one", {{.text = "  "}, {.text = "\n"}})),
          preparing("TWO", streams("say/two", {{.text = "TW", .finish = "length"}})),
          // It breaks off after its first words, which stand.
          preparing("THREE", streams("say/one", {{.text = "THR"}}, "close")),
          preparing("FOUR", fails("say/one", 503)),
          preparing("FOUR", fails("say/two", 429)),
      }),
      kSpeech,
      row(1, "assistant", "ONE") + row(2, "assistant", "TWO") + row(3, "assistant", "THREE") +
          row(4, "assistant", "FOUR") + row(5, "assistant", " \n") + row(6, "user", "HERS") +
          row(7, "assistant", "ELSEWHERE", "NULL", uuid_text(0xd2)) +
          "INSERT INTO engine.companion_affinity (session_id, user_id, instance_id) VALUES "
          "('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1', "
          "'00000000-0000-0000-0000-0000000000b1');",
      env);
  const std::string kept = server.text(std::string(kKept));
  const Reply reply = server.post(kPath, turn_user(), naming({6, 2, 7, 1, 5, 4, 3}));
  CHECK(reply.status == 200);
  const auto said = [](int n, std::string_view text, bool truncated, std::string_view model) {
    return std::format(
        R"({{"message_id":"{}","text":"{}","truncated":{},"model":"{}",)"
        R"("usage":{{"completion_tokens":1,"total_tokens":2}},"generation_id":"gen-{}"}})",
        uuid_text(n), text, truncated, model, model);
  };
  CHECK(reply.body ==
        std::format(R"({{"items":[{},{},{},{},{},{},{}]}})",
                    item_error(6, "not_speakable", "only her messages with text can be spoken"),
                    said(2, "TW", true, "say/two"),
                    item_error(7, "not_found", "no such message in this session"),
                    said(1, "[sighs] ONE", false, "say/one"),
                    item_error(5, "not_speakable", "only her messages with text can be spoken"),
                    item_error(4, "generation_failed", "no model produced the line"),
                    said(3, "THR", true, "say/one")));
  // The blank answer was paid for too. The table keeps the whole usage.
  CHECK(server.text("SELECT string_agg(concat_ws('|', generation_id, task, session_id = "
                    "'00000000-0000-0000-0000-0000000000d1', model, served_model, "
                    "usage->>'prompt_tokens'), ';' ORDER BY generation_id) FROM "
                    "engine.llm_generations") ==
        "gen-say/one|chat_speech|t|say/one|say/one|1;gen-say/two|chat_speech|t|say/two|say/two|1");
  CHECK(server.asked().size() == 6);
  CHECK(server.text(std::string(kKept)) == kept);
  CHECK(server.slots_free(turn_user()));
}

TEST_CASE("speech::what_the_model_is_told", "[db]") {
  constexpr std::string_view kFull =
      R"({"warmth":true,"trust":true,"intrigue":true,"intimacy":true,"patience":true,"tension":true})";
  ProviderServer server(
      script({streams("say/one", {{.text = "x"}})}),
      std::string(kSpeech) + "filter_prompt = \"BASE\"\ntop_p = 0.5\n",
      row(1, "user", "EARLY-1") + row(2, "assistant", "EARLY-2") + row(3, "system_error", "NEVER") +
          row(4, "user", "EARLY-4") + row(5, "assistant", "EARLY-5") + row(6, "user", "EARLY-6") +
          row(7, "assistant", "TONED",
              std::format(R"('{{"tone":"focused","affinity_scope":{}}}')", kFull)) +
          "INSERT INTO engine.companion_affinity (session_id, user_id, instance_id, intimacy, "
          "tension) VALUES ('00000000-0000-0000-0000-0000000000d1', "
          "'00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1', 0.7, "
          "0.7);");
  REQUIRE(server.post(kPath, turn_user(), naming({7})).status == 200);
  REQUIRE(server.post(kPath, turn_user(), naming({6 - 1}, R"(,"rewrite":true)")).status == 200);
  const std::vector<Value> asked = server.asked();
  REQUIRE(asked.size() == 2);
  const Value& toned = asked[0];
  CHECK(toned["stream"] == true);
  CHECK(toned["max_tokens"] == 400);
  CHECK(toned["top_p"] == 0.5);
  // Four rows are read before the line, and those that are not a turn's are dropped after that.
  CHECK(toned["messages"][1]["content"] ==
        "Earlier lines (context only):\nUser: EARLY-4\nHer: EARLY-5\nUser: EARLY-6\n\n"
        "The line to prepare:\nTONED");
  const std::string system = toned["messages"][0]["content"];
  CHECK(system.starts_with(std::format("p\n\nBASE\n\n{}\n\n{}\n\nShe said this with her mind on "
                                       "her work: brisk, even, brief.\n\nYou two are ",
                                       model_config::SPEECH_MODE_VERBATIM,
                                       model_config::SPEECH_TAGS_GUIDANCE)));
  CHECK(system.contains("gently alluring"));
  // Without a scope of its own the row takes the default one, which has no chemistry.
  const std::string plain = asked[1]["messages"][0]["content"];
  CHECK(plain.starts_with(std::format("p\n\nBASE\n\n{}\n\n{}\n\nYou two are ",
                                      model_config::SPEECH_MODE_REWRITE,
                                      model_config::SPEECH_TAGS_GUIDANCE)));
  CHECK(!plain.contains("alluring"));
}

// A date's lines are said as the relationship of the session it was made in stands.
TEST_CASE("speech::a_date_reads_its_parents_affinity", "[db]") {
  const std::string sub = uuid_text(0xd6);
  ProviderServer server(
      script({streams("say/one", {{.text = "x"}})}), kSpeech,
      std::format(
          "INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES "
          "('{0}', '00000000-0000-0000-0000-0000000000c1', "
          "'00000000-0000-0000-0000-0000000000b1', 'activity'); INSERT INTO "
          "engine.companion_affinity (session_id, user_id, instance_id, trust, intrigue) "
          "VALUES ('00000000-0000-0000-0000-0000000000d1', "
          "'00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1', "
          "0.95, 0.95); INSERT INTO engine.activities (session_id, sub_session_id, "
          "duration, place, content) VALUES ('00000000-0000-0000-0000-0000000000d1', '{0}', "
          "'short', 'park', 'a walk'); {1}",
          sub, row(1, "assistant", "LINE", "NULL", sub)));
  const Reply reply =
      server.post(std::format("/comp/chat/{}/messages/speech", sub), turn_user(), naming({1}));
  CHECK(reply.status == 200);
  REQUIRE(server.asked().size() == 1);
  CHECK(server.asked()[0]["messages"][0]["content"].get<std::string>().contains(
      "know each other inside out"));
}

TEST_CASE("speech::the_stream", "[db]") {
  ProviderServer server(script({
                            preparing("ONE", streams("say/one",
                                                     {
                                                         {.text = " "},
                                                         {.text = "[laughs] "},
                                                         {.text = ""},
                                                         {.text = "ONE "},
                                                     })),
                            preparing("TWO", streams("say/one", {{.text = "  "}})),
                            preparing("TWO", streams("say/two", {{.text = "TWO"}})),
                        }),
                        kSpeech, row(1, "assistant", "ONE") + row(2, "assistant", "TWO"));
  const auto delta = [](int n, std::string_view content) {
    return std::format(R"({{"type":"delta","message_id":"{}","content":"{}"}})", uuid_text(n),
                       content);
  };
  const auto done = [](int n, std::string_view text, std::string_view generation) {
    return std::format(R"({{"type":"done","message_id":"{}","text":"{}","truncated":false,)"
                       R"("usage":{},"generation_id":"{}"}})",
                       uuid_text(n), text, kUsage, generation);
  };
  // By the body, and by the header against the body.
  for (const auto& [more, headers] : std::map<std::string_view, std::string_view>{
           {R"(,"stream":true)", ""},
           {R"(,"stream":false)", kAcceptsStream},
       }) {
    const Reply reply = server.post(kPath, turn_user(), naming({1, 9, 2}, more), headers);
    CHECK(reply.status == 200);
    CHECK(reply.head.contains("content-type: text/event-stream\r\n"));
    Texts frames = events_of(reply.body);
    REQUIRE(!frames.empty());
    CHECK(frames.back() == R"({"type":"final"})");
    frames.pop_back();
    // The frames of one message keep their order.
    std::map<std::string, Texts> by_message;
    for (const std::string& frame : frames) {
      by_message[Value::parse(frame)["message_id"]].push_back(frame);
    }
    CHECK(by_message ==
          std::map<std::string, Texts>{
              {uuid_text(1),
               {delta(1, " [laughs] "), delta(1, "ONE "), done(1, "[laughs] ONE", "gen-say/one")}},
              {uuid_text(2), {delta(2, "TWO"), done(2, "TWO", "gen-say/two")}},
              {uuid_text(9),
               {std::format(R"({{"type":"item_error","message_id":"{}",)"
                            R"("code":"not_found",)"
                            R"("message":"no such message in this session"}})",
                            uuid_text(9))}},
          });
  }
}

TEST_CASE("speech::no_persona_ends_the_stream", "[db]") {
  FilterTurn turn(script({}), kSpeech);
  Texts frames;
  turn.run(pipeline::run_speech(
      turn.state(),
      {
          .session_id = turn_session(),
          .relationship = turn_session(),
          .instance_id = id("00000000-0000-0000-0000-0000000000bb"),
          .message_ids = {id(uuid_text(1))},
          .rewrite = false,
      },
      eros::server::testing::unwrap(turn.state().model_config->resolve_speech()),
      [&frames](const ProtocolFrame& frame) { frames.push_back(to_json_text(frame)); }));
  CHECK(frames ==
        Texts{R"({"type":"error","code":"internal","retryable":false,"message":"persona instance )"
              R"(not found","user_message":"服务出现问题，请稍后再试"})"});
}

// Either way to answer ends with its client: the calls stop, the slot is free, and what the call
// had cost by then is not recorded, as nothing is when a future is dropped.
TEST_CASE("speech::a_client_that_leaves", "[db]") {
  Value stalls = streams("say/one", {{.text = "WORDS"}}, "stall");
  ProviderServer server(script({stalls}), kSpeech,
                        row(1, "assistant", "ONE") + row(2, "assistant", "TWO"));
  {
    const auto client = server.send(kPath, turn_user(), naming({1, 2}, R"(,"stream":true)"));
    client->read_until("WORDS");
    client->read_until("WORDS");
    client->close();
  }
  CHECK(server.slots_free(turn_user()));
  {
    const auto client = server.send(kPath, turn_user(), naming({1, 2}));
    REQUIRE(server.asked_of(4));
    CHECK(!server.slots()->try_acquire(turn_user(), 1));
    client->close();
  }
  CHECK(server.slots_free(turn_user()));
  CHECK(server.asked().size() == 4);
  CHECK(server.text("SELECT count(*)::text FROM engine.llm_generations") == "0");
}
