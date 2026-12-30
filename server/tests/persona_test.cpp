// SPDX-License-Identifier: MIT
// The picture composer's route: what a request may hold, both ways to answer, the status and the
// audit row of each way it ends.
#include "config/env.hpp"
#include "support/filter_turn.hpp"
#include "support/provider_server.hpp"
#include "support/route_server.hpp"
#include "support/sealed_card.hpp"

#include "eros/core/json.hpp"
#include "eros/llm/model_config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using eros::core::Value;
using eros::llm::model_config::style_preset;
using eros::llm::model_config::StyleKey;
using eros::server::config::Env;
using eros::server::testing::answers;
using eros::server::testing::card_json;
using eros::server::testing::events_of;
using eros::server::testing::fails;
using eros::server::testing::ProviderServer;
using eros::server::testing::Reply;
using eros::server::testing::script;
using eros::server::testing::seal;
using eros::server::testing::streams;
using eros::server::testing::turn_user;
using Texts = std::vector<std::string>;

constexpr std::string_view kPath = "/persona/00000000-0000-0000-0000-0000000000b1/image/compose";
constexpr std::string_view kComposer = R"(
[tasks.chat_image_prompt_compose]
model = "draw/one"
fallback = ["draw/two"]
filter_prompt = { b = "COMPOSE" }
temperature = 0.5
max_tokens = 300
)";
constexpr std::string_view kLooks =
    R"(UPDATE engine.persona_genomes SET art_metadata = '{"appearance":" 银发 "}';)";
constexpr std::string_view kWhole =
    R"({"content":" 拍张照 ","scene":" 天台 ","style":"anime","aspect_ratio":"3:4",)"
    R"("prompt_variant":" b ","stream":false})";
constexpr std::string_view kStreamed =
    R"({"content":" 拍张照 ","scene":" 天台 ","style":"anime","aspect_ratio":"3:4",)"
    R"("prompt_variant":" b "})";
// The audit rows but for their ids and times.
constexpr std::string_view kEvents =
    "SELECT coalesce(jsonb_agg(to_jsonb(e) - 'id' - 'created_at' ORDER BY created_at), "
    "'[]')::text FROM engine.chat_images_events e";
constexpr std::string_view kGenerations =
    "SELECT coalesce(string_agg(concat_ws('|', generation_id, task, session_id IS NULL, model, "
    "served_model, usage->>'total_tokens'), ';' ORDER BY generation_id), '') FROM "
    "engine.llm_generations";

std::string pre_error(std::string_view code, std::string_view message, std::string_view shown) {
  return std::format(R"({{"code":"{}","message":"{}","user_message":"{}"}})", code, message, shown);
}

std::string repeated(std::string_view text, int times) {
  std::string out;
  for (int i = 0; i < times; ++i) {
    out += text;
  }
  return out;
}

// The rows, which must be one, and that one.
Value event_of(ProviderServer& server) {
  const Value rows = Value::parse(server.text(std::string(kEvents)));
  REQUIRE(rows.size() == 1);
  return rows[0];
}

// What every row of `kWhole` and `kStreamed` holds, up to how the call ended.
Value row_of(std::string_view source, std::string_view status, int attempts) {
  Value out = Value::parse(
      R"({"session_id":null,"user_id":"00000000-0000-0000-0000-0000000000c1",
          "instance_id":"00000000-0000-0000-0000-0000000000b1","variant":"b","subject":null,
          "caption":null,"composed_prompt":null,"generation_id":null,"last_failure":null,
          "llm_attempts":null,"gateway_errors":null,
          "inputs":{"appearance":"银发","clothing":"","body_state":"","current_state":"",
                    "place":"","last_place":"","partner_gender":"","intimacy":"",
                    "recent_scene":"天台","latest_user_msg":"拍张照","style":"anime",
                    "aspect_ratio":"3:4"}})");
  out["source"] = source;
  out["status"] = status;
  out["attempts"] = attempts;
  return out;
}

std::string composed(std::string_view subject) {
  return std::format("{}\n银发\n{}", style_preset(StyleKey::Anime), subject);
}

std::shared_ptr<Env> byoc_env() {
  auto env = std::make_shared<Env>();
  env->byoc_caller_secret = "byoc-0123456789abcdef0123456789abcdef";
  return env;
}

} // namespace

TEST_CASE("persona::what_a_compose_may_hold", "[db]") {
  const ProviderServer server(script({answers("draw/one", "subject")}), kComposer);
  const auto post = [&](std::string_view body) { return server.post(kPath, turn_user(), body); };
  const auto refused = [&](const std::string& body, std::string_view message,
                           std::string_view shown) {
    const Reply reply = post(body);
    CHECK(reply.status == 422);
    CHECK(reply.body == pre_error("unprocessable", message, shown));
  };
  const auto fields = [](std::string_view content, std::string_view scene) {
    return std::format(R"({{"content":"{}","scene":"{}","stream":false}})", content, scene);
  };
  refused(R"({"content":""})", "content must not be blank", "请输入内容");
  refused(R"({"content":" \n　"})", "content must not be blank", "请输入内容");
  // Characters, not bytes, and before the ends are trimmed.
  CHECK(post(fields(repeated("字", 4096), repeated("景", 8192))).status == 200);
  refused(fields(repeated("字", 4096) + " ", ""), "content exceeds 4096 chars",
          "内容过长，请缩短后重试");
  refused(fields("a", repeated("景", 8192) + " "), "scene exceeds 8192 chars",
          "场景过长，请缩短后重试");
  refused(R"({"content":"a","aspect_ratio":"2:1"})", "unsupported aspect_ratio",
          "不支持的画幅比例");
  refused(R"({"content":"a","aspect_ratio":""})", "unsupported aspect_ratio", "不支持的画幅比例");
  // The first of several faults, in the order of the fields.
  refused(fields(repeated("字", 4097), repeated("景", 8193)), "content exceeds 4096 chars",
          "内容过长，请缩短后重试");

  const auto rejected = [&](std::string_view body, std::string_view reason) {
    const Reply reply = post(body);
    CHECK(reply.status == 422);
    CHECK(reply.body.contains(reason));
  };
  rejected("{}", "missing field `content`");
  rejected(R"({"content":"a","stream":null})", "stream: invalid type: null, expected a boolean");
  rejected(R"({"content":"a","style":"oil"})", "style: unknown variant `oil`");
  CHECK(server.asked().size() == 1);
}

// Which of two faults is the one that is told.
TEST_CASE("persona::the_order_of_refusals", "[db]") {
  constexpr std::string_view kBlank = R"({"content":" "})";
  constexpr std::string_view kSound = R"({"content":"a"})";
  constexpr std::string_view kCarded = R"({"content":"a","character":"x"})";
  constexpr std::string_view kNone = "/persona/00000000-0000-0000-0000-0000000000bb/image/compose";
  constexpr std::string_view kTheirs =
      "/persona/00000000-0000-0000-0000-0000000000b2/image/compose";
  {
    const ProviderServer off(script({}), "[tasks.chat_companion]\nmodel = \"m\"\n");
    const Reply unadmitted = off.post(kNone, turn_user(), R"({"content":" ","character":"x"})");
    CHECK(unadmitted.status == 403);
    CHECK(unadmitted.body ==
          pre_error("byoc_forbidden", "byoc is not enabled on this deployment", "请求无效"));
    CHECK(off.post(kNone, turn_user(), kBlank).status == 422);
    const Reply missing = off.post(kNone, turn_user(), kSound);
    CHECK(missing.status == 404);
    CHECK(missing.body == R"({"error":"not_found","message":"not found: instance not found"})");
    const Reply theirs = off.post(kTheirs, turn_user(), kSound);
    CHECK(theirs.status == 403);
    CHECK(theirs.body ==
          pre_error("instance_forbidden", "instance not owned by JWT user", "无权访问该角色"));
    const Reply disabled = off.post(kPath, turn_user(), kSound);
    CHECK(disabled.status == 501);
    CHECK(disabled.body ==
          pre_error("compose_disabled",
                    "[tasks.chat_image_prompt_compose] is not configured on this deployment",
                    "该服务未启用图片提示词合成"));
  }
  ProviderServer server(script({}), kComposer, "", byoc_env());
  const std::string secret = "x-byoc-caller-secret: byoc-0123456789abcdef0123456789abcdef\r\n";
  CHECK(server.post(kTheirs, turn_user(), kCarded, secret).body.contains("instance_forbidden"));
  const Reply carded = server.post(kPath, turn_user(), kCarded, secret);
  CHECK(carded.status == 400);
  CHECK(carded.body ==
        pre_error("invalid_payload", "character is only accepted for a BYOC instance", "请求无效"));
  const auto one = server.slots()->try_acquire(turn_user(), 3);
  const auto two = server.slots()->try_acquire(turn_user(), 3);
  const auto three = server.slots()->try_acquire(turn_user(), 3);
  const Reply full = server.post(kPath, turn_user(), kSound);
  CHECK(full.status == 429);
  CHECK(full.body ==
        pre_error("rate_limited", "per-user stream cap reached", "请求过多，请稍后再试"));
  CHECK(server.asked().empty());
  CHECK(server.text(std::string(kEvents)) == "[]");
}

TEST_CASE("persona::the_whole_answer", "[db]") {
  ProviderServer server(
      script({
          fails("draw/one", 503),
          answers("draw/two", R"({"prompt":" a windswept portrait ","caption":" 风好大 "})"),
      }),
      kComposer, kLooks);
  const Reply reply = server.post(kPath, turn_user(), kWhole);
  CHECK(reply.status == 200);
  CHECK(reply.body ==
        std::format(R"({{"composed_prompt":{},"subject":"a windswept portrait",)"
                    R"("caption":"风好大","model":"draw/two","generation_id":"gen-draw/two"}})",
                    Value(composed("a windswept portrait")).dump()));

  Value row = row_of("compose_endpoint", "ok", 2);
  row["subject"] = "a windswept portrait";
  row["caption"] = "风好大";
  row["composed_prompt"] = composed("a windswept portrait");
  row["generation_id"] = "gen-draw/two";
  Value stored = event_of(server);
  // The hop that failed stays in the row of a success.
  REQUIRE(stored["llm_attempts"].size() == 1);
  CHECK(stored["llm_attempts"][0]["model"] == "draw/one");
  CHECK(stored["llm_attempts"][0]["http_status"] == 503);
  stored["llm_attempts"] = nullptr;
  CHECK(stored == row);
  CHECK(server.text(std::string(kGenerations)) ==
        "gen-draw/two|chat_image_prompt_compose|t|draw/two|draw/two|2");

  const auto asked = server.asked();
  REQUIRE(asked.size() == 2);
  CHECK(asked[0]["messages"][0] == Value::parse(R"({"role":"system","content":"COMPOSE"})"));
  CHECK(asked[0]["messages"][1]["content"] ==
        "[人物外观]\n银发\n\n[此刻穿着]\n（无）\n\n[身体状态]\n（无）\n\n[最近场景]\n天台\n\n"
        "[对方最新消息]\n拍张照\n\n[风格]\nanime\n\n[画幅]\n3:4");
  CHECK(asked[0]["temperature"] == 0.5);
  CHECK(asked[0]["max_tokens"] == 300);
  CHECK(server.slots_free(turn_user()));
}

// A reply that is no JSON is the subject itself. A variant the composer does not have is none, and
// the style is realistic when none is named.
TEST_CASE("persona::a_plain_reply_and_the_defaults", "[db]") {
  ProviderServer server(script({answers("draw/one", "a quiet portrait")}), kComposer);
  const Reply reply = server.post(
      kPath, turn_user(), R"({"content":"a","stream":false,"prompt_variant":"nope","x":1})");
  CHECK(reply.status == 200);
  CHECK(reply.json()["composed_prompt"] ==
        std::format("{}\na quiet portrait", style_preset(StyleKey::Realistic)));
  CHECK(reply.json()["caption"].is_null());
  const Value row = event_of(server);
  CHECK(row["variant"].is_null());
  CHECK(row["inputs"]["style"] == "realistic");
  CHECK(row["inputs"]["aspect_ratio"] == "");
  CHECK(server.asked()[0]["messages"][0]["content"] != "COMPOSE");
}

// Without a prompt the answer is an ordinary error, in both modes alike.
TEST_CASE("persona::an_exhausted_chain", "[db]") {
  bool stream = false;
  SECTION("whole") {}
  SECTION("streamed") { stream = true; }
  const std::string_view body = stream ? kStreamed : kWhole;
  const std::string_view source = stream ? "compose_endpoint_stream" : "compose_endpoint";
  SECTION("the provider's status passes through") {
    ProviderServer server(script({fails("draw/one", 500), fails("draw/two", 529)}), kComposer,
                          kLooks);
    const Reply reply = server.post(kPath, turn_user(), body);
    CHECK(reply.status == 529);
    const Value json = reply.json();
    CHECK(json["error"] == "upstream");
    CHECK(json["upstream_status"] == 529);
    CHECK(json["provider_code"] == "529");
    CHECK(json["retryable"] == true);
    Value stored = event_of(server);
    CHECK(stored["llm_attempts"].size() == 2);
    stored["llm_attempts"] = nullptr;
    Value row = row_of(source, "exhausted", 2);
    row["last_failure"] = "upstream_error";
    CHECK(stored == row);
    CHECK(server.text(std::string(kGenerations)).empty());
  }
  SECTION("a blank answer is the gateway's failure") {
    ProviderServer server(
        stream ? script({streams("draw/one", {{.text = ""}}), streams("draw/two", {{.text = ""}})})
               : script({answers("draw/one", " "), answers("draw/two", "\n")}),
        kComposer, kLooks);
    const Reply reply = server.post(kPath, turn_user(), body);
    CHECK(reply.status == 502);
    CHECK(reply.body ==
          R"({"error":"upstream","gateway_kind":"chain_exhausted","message":"upstream failure: )"
          R"(image composer chain exhausted: empty","retryable":true})");
    Value row = row_of(source, "exhausted", 2);
    row["last_failure"] = "empty";
    row["generation_id"] = "gen-draw/two";
    CHECK(event_of(server) == row);
    // The first model was paid for as well.
    CHECK(server.text(std::string(kGenerations)) ==
          "gen-draw/one|chat_image_prompt_compose|t|draw/one|draw/one|2;"
          "gen-draw/two|chat_image_prompt_compose|t|draw/two|draw/two|2");
  }
}

TEST_CASE("persona::the_stream", "[db]") {
  ProviderServer server(script({
                            fails("draw/one", 429),
                            streams("draw/two",
                                    {
                                        {.text = ""},
                                        {.text = R"({"prompt":"a windswept )"},
                                        {.text = ""},
                                        {.text = R"(portrait","caption":"风好大"})"},
                                    }),
                        }),
                        kComposer, kLooks);
  const Reply reply = server.post(kPath, turn_user(), kStreamed);
  CHECK(reply.status == 200);
  CHECK(reply.head.contains("content-type: text/event-stream\r\n"));
  CHECK(events_of(reply.body) ==
        Texts{R"({"type":"delta","content":"{\"prompt\":\"a windswept "})",
              R"({"type":"delta","content":"portrait\",\"caption\":\"风好大\"}"})",
              std::format(R"({{"type":"done","composed_prompt":{},)"
                          R"("subject":"a windswept portrait","caption":"风好大",)"
                          R"("model":"draw/two","generation_id":"gen-draw/two"}})",
                          Value(composed("a windswept portrait")).dump())});
  Value row = row_of("compose_endpoint_stream", "ok", 2);
  row["subject"] = "a windswept portrait";
  row["caption"] = "风好大";
  row["composed_prompt"] = composed("a windswept portrait");
  row["generation_id"] = "gen-draw/two";
  Value stored = event_of(server);
  REQUIRE(stored["llm_attempts"].size() == 1);
  CHECK(stored["llm_attempts"][0]["http_status"] == 429);
  stored["llm_attempts"] = nullptr;
  CHECK(stored == row);
  CHECK(server.asked().size() == 2);
  CHECK(server.asked()[1]["stream"] == true);
  CHECK(server.slots_free(turn_user()));
}

// A stream that broke off before its first text was still paid for, and its row says which it was.
TEST_CASE("persona::a_stream_that_dies_before_its_first_text", "[db]") {
  ProviderServer server(script({
                            streams("draw/one", {{.text = ""}}, "close"),
                            streams("draw/two", {{.text = ""}}, "close"),
                        }),
                        kComposer, kLooks);
  const Reply reply = server.post(kPath, turn_user(), kStreamed);
  CHECK(reply.status == 502);
  CHECK(reply.json()["gateway_kind"] == "transport");
  Value stored = event_of(server);
  REQUIRE(stored["gateway_errors"].size() == 2);
  CHECK(stored["gateway_errors"][1]["model"] == "draw/two");
  stored["gateway_errors"] = nullptr;
  Value row = row_of("compose_endpoint_stream", "exhausted", 2);
  row["last_failure"] = "gateway_error";
  row["generation_id"] = "gen-draw/two";
  CHECK(stored == row);
  CHECK(server.text(std::string(kGenerations)) ==
        "gen-draw/one|chat_image_prompt_compose|t|draw/one|draw/one|2;"
        "gen-draw/two|chat_image_prompt_compose|t|draw/two|draw/two|2");
}

// Once a model has given text no other is asked.
TEST_CASE("persona::a_stream_that_ends_without_a_prompt", "[db]") {
  Value rule;
  std::string last_failure;
  bool died = false;
  Texts deltas;
  SECTION("it breaks off") {
    rule = streams("draw/one", {{.text = "half"}}, "close");
    last_failure = "gateway_error";
    deltas = {R"({"type":"delta","content":"half"})"};
    died = true;
  }
  SECTION("white space") {
    rule = streams("draw/one", {{.text = " "}, {.text = "\n"}});
    last_failure = "empty";
    deltas = {R"({"type":"delta","content":" "})", R"({"type":"delta","content":"\n"})"};
  }
  SECTION("no prompt in the JSON") {
    rule = streams("draw/one", {{.text = R"({"prompt":" "})"}});
    last_failure = "empty_prompt";
    deltas = {R"({"type":"delta","content":"{\"prompt\":\" \"}"})"};
  }
  ProviderServer server(script({rule, streams("draw/two", {{.text = "never"}})}), kComposer,
                        kLooks);
  const Reply reply = server.post(kPath, turn_user(), kStreamed);
  CHECK(reply.status == 200);
  Texts frames = events_of(reply.body);
  REQUIRE(!frames.empty());
  const Value error = Value::parse(frames.back());
  frames.pop_back();
  CHECK(frames == deltas);
  CHECK(error["type"] == "error");
  CHECK(error["code"] == "upstream_unavailable");
  CHECK(error["retryable"] == true);
  CHECK(error["user_message"] == "服务出现问题，请稍后再试");
  if (died) {
    CHECK(error["message"].get<std::string>().starts_with("composer stream failed: "));
  } else {
    CHECK(error["message"] == "composer returned no usable prompt");
  }
  Value stored = event_of(server);
  CHECK(stored["gateway_errors"].size() == (died ? 1U : 0U));
  stored["gateway_errors"] = nullptr;
  Value row = row_of("compose_endpoint_stream", "exhausted", 1);
  row["last_failure"] = last_failure;
  row["generation_id"] = "gen-draw/one";
  CHECK(stored == row);
  CHECK(server.text(std::string(kGenerations)) ==
        "gen-draw/one|chat_image_prompt_compose|t|draw/one|draw/one|2");
  CHECK(server.asked().size() == 1);
}

// Fifteen seconds cover the opening, the first text and the rest. The three calls run side by
// side, each against a server of its own.
TEST_CASE("persona::the_time_limit", "[db]") {
  constexpr std::string_view kOne = "[tasks.chat_image_prompt_compose]\nmodel = \"draw/one\"\n";
  Value late = streams("draw/one", {{.text = "x"}});
  late["respond"]["delay_ms"] = 30'000;
  ProviderServer opening(script({late}), kOne);
  ProviderServer silent(script({streams("draw/one", {{.text = ""}}, "stall")}), kOne);
  ProviderServer speaking(script({streams("draw/one", {{.text = "half"}}, "stall")}), kOne);
  const auto to_opening = opening.send(kPath, turn_user(), R"({"content":"a"})");
  const auto to_silent = silent.send(kPath, turn_user(), R"({"content":"a"})");
  const auto to_speaking = speaking.send(kPath, turn_user(), R"({"content":"a"})");
  // The client itself waits ten seconds for an answer.
  std::this_thread::sleep_for(std::chrono::seconds(10));

  const Reply unopened = ProviderServer::read(*to_opening);
  CHECK(unopened.status == 504);
  CHECK(unopened.body ==
        R"({"error":"upstream","gateway_kind":"open_timeout","message":"upstream failure: )"
        R"(compose stream open timeout after 15s","retryable":true})");
  CHECK(event_of(opening)["gateway_errors"][0]["kind"] == "open_timeout");

  const Reply unspoken = ProviderServer::read(*to_silent);
  CHECK(unspoken.status == 504);
  CHECK(unspoken.body ==
        R"({"error":"upstream","gateway_kind":"total_timeout","message":"upstream failure: )"
        R"(compose stream timeout after 15s","retryable":true})");
  // The id this one had named is dropped, unlike that of a stream that broke.
  CHECK(event_of(silent)["generation_id"].is_null());
  CHECK(silent.text(std::string(kGenerations)).empty());

  const Reply spoken = ProviderServer::read(*to_speaking);
  CHECK(spoken.status == 200);
  CHECK(
      events_of(spoken.body) ==
      Texts{R"({"type":"delta","content":"half"})",
            R"({"type":"error","code":"timeout","retryable":true,)"
            R"("message":"composer stream timed out","user_message":"服务出现问题，请稍后再试"})"});
  CHECK(event_of(speaking)["generation_id"] == "gen-draw/one");
  CHECK(event_of(speaking)["last_failure"] == "gateway_error");
}

// Nothing is recorded for a client that leaves, as nothing is when a future is dropped.
TEST_CASE("persona::a_client_that_leaves", "[db]") {
  ProviderServer server(script({streams("draw/one", {{.text = "WORDS"}}, "stall")}), kComposer);
  for (const bool stream : {true, false}) {
    const auto client = server.send(kPath, turn_user(), stream ? kStreamed : kWhole);
    if (stream) {
      client->read_until("WORDS");
    } else {
      REQUIRE(server.asked_of(2));
    }
    CHECK(!server.slots()->try_acquire(turn_user(), 1));
    client->close();
    CHECK(server.slots_free(turn_user()));
  }
  CHECK(server.asked().size() == 2);
  CHECK(server.text(std::string(kEvents)) == "[]");
  CHECK(server.text(std::string(kGenerations)).empty());
}

TEST_CASE("persona::a_card_of_its_own", "[db]") {
  constexpr std::string_view kSealed =
      "/persona/00000000-0000-0000-0000-0000000000b5/image/compose";
  std::array<std::uint8_t, 32> key{};
  key.fill(7);
  ProviderServer server(script({answers("draw/one", "subject")}), kComposer,
                        "INSERT INTO engine.persona_instances (id, owner_uid, byoc_key) VALUES "
                        "('00000000-0000-0000-0000-0000000000b5', "
                        "'00000000-0000-0000-0000-0000000000c1', decode(repeat('07', 32), 'hex'));",
                        byoc_env());
  const auto body = [](std::string_view card) {
    return std::format(R"({{"content":"a","stream":false,"character":"{}"}})", card);
  };
  const std::string card =
      seal(key, card_json("Mira", "p", Value::parse(R"({"appearance":"RED HAIR"})")));
  const std::string secret = "x-byoc-caller-secret: byoc-0123456789abcdef0123456789abcdef\r\n";

  const Reply unadmitted = server.post(kSealed, turn_user(), body(card));
  CHECK(unadmitted.status == 403);
  CHECK(unadmitted.body ==
        pre_error("byoc_forbidden", "byoc caller secret missing or wrong", "请求无效"));
  const Reply without = server.post(kSealed, turn_user(), R"({"content":"a"})");
  CHECK(without.status == 400);
  CHECK(without.body ==
        pre_error("invalid_payload", "character is required for a BYOC instance", "请求无效"));
  key.fill(8);
  CHECK(server.post(kSealed, turn_user(), body(seal(key, card_json("Mira", "p"))), secret).status ==
        403);
  CHECK(server.asked().empty());

  const Reply reply = server.post(kSealed, turn_user(), body(card), secret);
  CHECK(reply.status == 200);
  CHECK(reply.json()["composed_prompt"] ==
        std::format("{}\nRED HAIR\nsubject", style_preset(StyleKey::Realistic)));
  CHECK(event_of(server)["inputs"]["appearance"] == "RED HAIR");
}
