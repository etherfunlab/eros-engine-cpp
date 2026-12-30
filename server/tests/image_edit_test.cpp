// SPDX-License-Identifier: MIT
// The route that revises a picture she sent: what it refuses and in which order, what the composer
// is told, the rows of each kind of edit, and the work that follows one.
#include "config/env.hpp"
#include "support/filter_turn.hpp"
#include "support/provider_server.hpp"
#include "support/repo_test.hpp"
#include "support/route_server.hpp"
#include "support/sealed_card.hpp"

#include "eros/core/base64.hpp"
#include "eros/core/json.hpp"
#include "eros/llm/model_config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using eros::core::Value;
using eros::llm::model_config::style_preset;
using eros::llm::model_config::StyleKey;
using eros::server::config::Env;
using eros::server::testing::answers;
using eros::server::testing::card_json;
using eros::server::testing::fails;
using eros::server::testing::ProviderServer;
using eros::server::testing::Reply;
using eros::server::testing::script;
using eros::server::testing::seal;
using eros::server::testing::turn_user;

constexpr std::string_view kEditor = R"(
[tasks.chat_image_edit_compose]
model = "edit/one"
fallback = ["edit/two"]
filter_prompt = { b = "REVISE" }
temperature = 0.5
max_tokens = 300
)";
constexpr std::string_view kWholeTurn = R"(
[tasks.chat_image_edit_compose]
model = "edit/one"
[tasks.chat_companion]
model = "say/one"
[tasks.chat_companion.tiers.gold]
model = "say/gold"
allow_traits = ["kept"]
[[tasks.chat_companion.output_regex]]
models = ["say/one", "say/gold"]
pattern = '\s*\[note:[^\]]*\]'
[tasks.affinity_evaluation]
model = "judge/one"
)";
constexpr std::string_view kWritten = R"({"prompt":" in a red dress ","caption":" 换了条裙子 "})";
constexpr std::string_view kVerdict =
    R"({"warmth": 2, "trust": {"grade": 1, "direction": "up"}, "intrigue": {"grade": 0, "direction": "up"}, "intimacy": {"grade": 0, "direction": "up"}, "tension": {"grade": 0, "direction": "up"}, "patience": 2, "reason": "REASON"})";

// `...f1` is a picture that answered `...f0`, `...f2` an event's picture, `...f3` a line without
// one. `...d7` is a group. She has looks, and the pair a streak of silences.
constexpr std::string_view kPictures = R"(
UPDATE engine.persona_genomes SET art_metadata = '{"appearance":" 银发 "}';
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES
  ('00000000-0000-0000-0000-0000000000f0', '00000000-0000-0000-0000-0000000000d1', 'user',
   '拍张照', now() - interval '3 minutes');
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, user_message_id,
                                  metadata) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000d1', 'assistant', '',
   now() - interval '2 minutes', '00000000-0000-0000-0000-0000000000f0',
   '{"image":{"prompt":" on a rooftop ","caption":" 在天台看夕阳 ","aspect_ratio":"3:4",
   "image_ref":"face"}}'),
  ('00000000-0000-0000-0000-0000000000f2', '00000000-0000-0000-0000-0000000000d1', 'assistant', '',
   now() - interval '1 minute', NULL, '{"image":{"image_ref":"face"}}'),
  ('00000000-0000-0000-0000-0000000000f3', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   'words', now() - interval '1 minute', '00000000-0000-0000-0000-0000000000f0', NULL);
INSERT INTO engine.chat_sessions (id, user_id, channel) VALUES
  ('00000000-0000-0000-0000-0000000000d7', '00000000-0000-0000-0000-0000000000c1', 'group');
INSERT INTO engine.companion_affinity (session_id, user_id, instance_id, ghost_streak) VALUES
  ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 2);
)";
// The rows an edit stored, oldest first; the assistant's with its text, action and metadata.
constexpr std::string_view kStored =
    "SELECT coalesce(jsonb_agg(jsonb_build_object('id', id, 'role', role, 'content', content, "
    "'answers', user_message_id, 'metadata', metadata, 'generation', generation_id, 'attempts', "
    "llm_attempts) ORDER BY sent_at), '[]')::text FROM engine.chat_messages WHERE id::text NOT "
    "LIKE '00000000-0000-0000-0000-0000000000f_'";
constexpr std::string_view kPainted =
    "SELECT coalesce(jsonb_agg(to_jsonb(e) - 'id' - 'created_at'), '[]')::text FROM "
    "engine.chat_images_events e";
// The affinity events, each with the evaluator's reason or why it was not asked.
constexpr std::string_view kEvents =
    "SELECT coalesce(string_agg(concat_ws('|', e.event_type, coalesce(e.user_message_id::text, "
    "'none'), jsonb_strip_nulls(jsonb_build_object('affinity_reason', "
    "e.context->'affinity_reason', 'eval_skip_reason', e.context->'eval_skip_reason'))::text), "
    "';' ORDER BY e.created_at), '') FROM engine.companion_affinity_events e";
constexpr std::string_view kStreak = "SELECT ghost_streak::text FROM engine.companion_affinity";

std::string path_of(std::string_view session, std::string_view message) {
  return std::format("/v2/comp/session/00000000-0000-0000-0000-0000000000{}/message/"
                     "00000000-0000-0000-0000-0000000000{}/image/edit",
                     session, message);
}
std::string edit_path() { return path_of("d1", "f1"); }

std::string error_body(std::string_view code, std::string_view message) {
  return std::format(R"({{"error":"{}","message":"{}"}})", code, message);
}

Value parsed(ProviderServer& server, std::string_view sql) {
  return Value::parse(server.text(std::string(sql)));
}

std::string composed(StyleKey style, std::string_view subject) {
  return std::format("{}\n银发\n{}", style_preset(style), subject);
}

std::string encoded(std::string_view text) {
  return eros::core::base64::encode(text, eros::core::base64::STANDARD);
}

// The bodies of the requests to `model`.
std::vector<Value> asked_of(const ProviderServer& server, std::string_view model) {
  std::vector<Value> out;
  for (Value& body : server.asked()) {
    if (body["model"] == std::string(model)) {
      out.push_back(std::move(body));
    }
  }
  return out;
}

std::string event_of(std::string_view instruction_id, std::string_view context) {
  return std::format("message|{}|{}", instruction_id, context);
}

} // namespace

TEST_CASE("image_edit::an_edit", "[db]") {
  ProviderServer server(script({fails("edit/one", 503), answers("edit/two", kWritten)}), kEditor,
                        kPictures);
  const Reply reply = server.post(
      edit_path(), turn_user(),
      R"({"instruction":" 换套衣服 ","style":"anime","prompt_variant":" b ","tier":"X y"})");
  REQUIRE(reply.status == 200);
  const std::string id = reply.json()["message_id"];
  // The aspect ratio is the first picture's, and what there is none of is left out.
  CHECK(reply.body ==
        std::format(R"({{"message_id":"{}","edit_of":"00000000-0000-0000-0000-0000000000f1",)"
                    R"("composed_prompt":"{}","image_ref":"previous","aspect_ratio":"3:4",)"
                    R"("caption":"换了条裙子","action_type":"reply_image"}})",
                    id, encoded(composed(StyleKey::Anime, "in a red dress"))));

  const auto asked = asked_of(server, "edit/two");
  REQUIRE(asked.size() == 1);
  CHECK(asked[0]["messages"][0]["content"] == "REVISE");
  CHECK(asked[0]["messages"][1]["content"] ==
        "[人物外观]\n银发\n\n[原图]\non a rooftop\n在天台看夕阳\n\n[修改要求]\n换套衣服\n\n[风格]\n"
        "anime\n\n[画幅]\n3:4");
  CHECK(asked[0]["temperature"] == 0.5);
  CHECK(asked[0]["max_tokens"] == 300);

  Value painted = parsed(server, kPainted);
  REQUIRE(painted.size() == 1);
  REQUIRE(painted[0]["llm_attempts"].size() == 1);
  painted[0]["llm_attempts"] = nullptr;
  Value row = Value::parse(R"({"source":"image_edit","status":"ok","attempts":2,"variant":"b",
      "user_id":"00000000-0000-0000-0000-0000000000c1","subject":"in a red dress",
      "instance_id":"00000000-0000-0000-0000-0000000000b1","caption":"换了条裙子",
      "session_id":"00000000-0000-0000-0000-0000000000d1","generation_id":"gen-edit/two",
      "last_failure":null,"llm_attempts":null,"gateway_errors":null,
      "inputs":{"appearance":"银发","source_message_id":"00000000-0000-0000-0000-0000000000f1",
                "source_subject":"on a rooftop","source_caption":"在天台看夕阳",
                "instruction":"换套衣服","style":"anime","aspect_ratio":"3:4"}})");
  row["composed_prompt"] = composed(StyleKey::Anime, "in a red dress");
  CHECK(painted[0] == row);

  Value stored = Value::parse(R"([{"role":"assistant","content":"","generation":null,
      "answers":"00000000-0000-0000-0000-0000000000f0","attempts":null,
      "metadata":{"image":{"prompt":"in a red dress","image_ref":"previous","aspect_ratio":"3:4",
      "caption":"换了条裙子","compose_variant":"b","compose_model":"edit/two",
      "compose_generation_id":"gen-edit/two",
      "edit_of":"00000000-0000-0000-0000-0000000000f1"}}}])");
  stored[0]["id"] = id;
  stored[0]["metadata"]["image"]["compose_event_id"] =
      server.text("SELECT id::text FROM engine.chat_images_events");
  CHECK(parsed(server, kStored) == stored);
  // Nothing follows an edit nobody asked more of.
  CHECK(server.slots_free(turn_user()));
  CHECK(server.asked().size() == 2);
  CHECK(server.text(std::string(kStreak)) == "2");
}

// A deployment with the chat's composer alone revises pictures by its models, under the engine's
// own prompt. A picture whose marker says nothing has nothing to tell.
TEST_CASE("image_edit::the_chat_composers_chain", "[db]") {
  ProviderServer server(script({answers("draw/one", "a quiet portrait")}),
                        "[tasks.chat_image_prompt_compose]\nmodel = \"draw/one\"\n"
                        "filter_prompt = \"COMPOSE\"\n",
                        std::string(kPictures) +
                            "UPDATE engine.chat_messages SET user_message_id = "
                            "'00000000-0000-0000-0000-0000000000f0' WHERE id = "
                            "'00000000-0000-0000-0000-0000000000f2';"
                            "UPDATE engine.persona_genomes SET art_metadata = '{}';");
  const Reply reply =
      server.post(path_of("d1", "f2"), turn_user(), R"({"instruction":"换套衣服"})");
  REQUIRE(reply.status == 200);
  CHECK(!reply.json().contains("aspect_ratio"));
  CHECK(!reply.json().contains("caption"));
  CHECK(reply.json()["composed_prompt"] ==
        encoded(std::format("{}\na quiet portrait", style_preset(StyleKey::Realistic))));
  const auto asked = server.asked();
  REQUIRE(asked.size() == 1);
  CHECK(asked[0]["messages"][0]["content"] != "COMPOSE");
  CHECK(asked[0]["messages"][1]["content"] ==
        "[人物外观]\n（无）\n\n[原图]\n（无）\n\n[修改要求]\n换套衣服\n\n[风格]\nrealistic\n\n"
        "[画幅]\n（未指定）");
  CHECK(server.text("SELECT task FROM engine.llm_generations") == "chat_image_edit_compose");
  CHECK(parsed(server, kPainted)[0]["inputs"]["aspect_ratio"] == "");
}

TEST_CASE("image_edit::an_exhausted_chain", "[db]") {
  ProviderServer server(script({answers("edit/one", " "), fails("edit/two", 529)}), kEditor,
                        kPictures);
  const Reply reply = server.post(edit_path(), turn_user(),
                                  R"({"instruction":"换套衣服","persist_instruction":true})");
  CHECK(reply.status == 529);
  CHECK(reply.json()["error"] == "upstream");
  const Value painted = parsed(server, kPainted);
  REQUIRE(painted.size() == 1);
  CHECK(painted[0]["status"] == "exhausted");
  CHECK(painted[0]["last_failure"] == "upstream_error");
  CHECK(painted[0]["attempts"] == 2);
  CHECK(painted[0]["composed_prompt"].is_null());
  CHECK(painted[0]["inputs"]["instruction"] == "换套衣服");
  CHECK(parsed(server, kStored).empty());
}

// The instruction becomes a message the new picture answers, for an event's picture too.
TEST_CASE("image_edit::a_stored_instruction", "[db]") {
  ProviderServer server(script({answers("edit/one", kWritten)}), kEditor, kPictures);
  const Reply reply = server.post(
      path_of("d1", "f2"), turn_user(),
      R"({"instruction":" 换套衣服 ","persist_instruction":true,"aspect_ratio":"1:1"})");
  REQUIRE(reply.status == 200);
  const Value body = reply.json();
  CHECK(body["aspect_ratio"] == "1:1");
  CHECK(body["action_type"] == "reply_image");
  const Value stored = parsed(server, kStored);
  REQUIRE(stored.size() == 2);
  CHECK(stored[0]["id"] == body["instruction_message_id"]);
  CHECK(stored[0]["role"] == "user");
  CHECK(stored[0]["content"] == "换套衣服");
  CHECK(stored[0]["metadata"]["reply_to_message_id"] == "00000000-0000-0000-0000-0000000000f2");
  CHECK(stored[1]["id"] == body["message_id"]);
  CHECK(stored[1]["answers"] == stored[0]["id"]);
  // Without the dice an edit is no chat turn, and its row has none of a turn's fields.
  CHECK(stored[1]["metadata"].size() == 1);
  CHECK(server.text(std::string(kStreak)) == "2");
  CHECK(server.asked().size() == 1);
}

TEST_CASE("image_edit::she_says_something_with_it", "[db]") {
  ProviderServer server(script({
                            answers("edit/one", kWritten),
                            answers("say/gold", " 新造型来啦 [note: a marker]"),
                            answers("judge/one", kVerdict),
                        }),
                        kWholeTurn, kPictures);
  const Reply reply = server.post(
      edit_path(), turn_user(),
      R"({"instruction":" 换套衣服 ","persist_instruction":true,"reply_with_text":1,"tier":"gold",)"
      R"("prompt_traits":[{"tag":"kept","text":"KEPT"},{"tag":"gone","text":"GONE"}],)"
      R"("user_timezone":"America/Los_Angeles","user_country":"US"})");
  REQUIRE(reply.status == 200);
  const Value body = reply.json();
  CHECK(body["action_type"] == "reply_text_image");
  CHECK(body["reply_text"] == "新造型来啦");

  const Value stored = parsed(server, kStored);
  REQUIRE(stored.size() == 2);
  CHECK(stored[0]["id"] == body["instruction_message_id"]);
  CHECK(stored[1]["answers"] == stored[0]["id"]);
  CHECK(stored[1]["content"] == "新造型来啦");
  CHECK(stored[1]["generation"] == "gen-say/gold");
  Value metadata = stored[1]["metadata"];
  CHECK(metadata["image"]["prompt"] == "in a red dress");
  metadata.erase("image");
  CHECK(metadata == Value::parse(R"({"prompt_traits":["kept"],"tier":"gold",
                                     "user_timezone":"America/Los_Angeles","user_country":"US"})"));

  const auto said = asked_of(server, "say/gold");
  REQUIRE(said.size() == 1);
  const std::string system = said[0]["messages"][0]["content"];
  CHECK(system.contains("KEPT"));
  CHECK(!system.contains("GONE"));
  CHECK(system.contains("[quote]"));
  CHECK(system.contains("用户：拍张照\nAria：[你的照片：在天台看夕阳]"));
  CHECK(system.contains("你已经按对方的要求把照片改好，随这条回复一起发出——新照片里换了条裙子"
                        "。照片已经在对方眼前，直接说贴着它的话"));
  CHECK(said[0]["messages"].back()["content"] == "换套衣服");

  // The turn is judged like any other, and ends the streak.
  server.until(kEvents,
               event_of(stored[0]["id"].get<std::string>(), R"({"affinity_reason": "REASON"})"));
  CHECK(server.text(std::string(kStreak)) == "0");
  const auto judged = asked_of(server, "judge/one");
  REQUIRE(judged.size() == 1);
  CHECK(judged[0].dump().contains("新造型来啦"));
}

// The turn is the picture alone when the dice say so, and when the words fail or come to nothing.
TEST_CASE("image_edit::a_whole_turn_without_words", "[db]") {
  std::string_view odds = "1.0";
  Value words = answers("say/one", "never");
  std::size_t calls = 1;
  std::size_t attempts = 0;
  SECTION("the dice") {
    odds = "0";
    calls = 0;
  }
  SECTION("the model fails") {
    words = fails("say/one", 500);
    attempts = 1;
  }
  SECTION("the rules leave nothing") { words = answers("say/one", "[note: nothing else]"); }
  ProviderServer server(
      script({answers("edit/one", kWritten), words, answers("judge/one", kVerdict)}), kWholeTurn,
      kPictures);
  const Reply reply = server.post(
      edit_path(), turn_user(),
      std::format(R"({{"instruction":"换套衣服","persist_instruction":true,"reply_with_text":{}}})",
                  odds));
  REQUIRE(reply.status == 200);
  const Value body = reply.json();
  CHECK(body["action_type"] == "reply_image");
  CHECK(!body.contains("reply_text"));
  CHECK(asked_of(server, "say/one").size() == calls);
  const Value stored = parsed(server, kStored);
  REQUIRE(stored.size() == 2);
  CHECK(stored[1]["content"] == "");
  CHECK(stored[1]["attempts"].size() == attempts);
  // The tags are the words' own: a turn that asked for none has no list of them.
  CHECK(stored[1]["metadata"].contains("prompt_traits") == (calls == 1));
  // The judge hears the picture's caption in place of words.
  server.until(kEvents,
               event_of(stored[0]["id"].get<std::string>(), R"({"affinity_reason": "REASON"})"));
  CHECK(asked_of(server, "judge/one")[0].dump().contains("换了条裙子"));
  CHECK(server.text(std::string(kStreak)) == "0");
}

// The evaluator alone, for an edit that asks for it; the dice count for nothing without a stored
// instruction.
TEST_CASE("image_edit::a_judged_edit", "[db]") {
  ProviderServer server(script({answers("edit/one", kWritten), answers("judge/one", kVerdict)}),
                        kWholeTurn, kPictures);
  bool persist = false;
  SECTION("on the first picture's message") {}
  SECTION("on its own") { persist = true; }
  const Reply reply = server.post(
      edit_path(), turn_user(),
      persist ? R"({"instruction":"换套衣服","evaluate_affinity":true,"persist_instruction":true})"
              : R"({"instruction":"换套衣服","evaluate_affinity":true,"reply_with_text":1})");
  REQUIRE(reply.status == 200);
  CHECK(reply.json()["action_type"] == "reply_image");
  server.until(kEvents, event_of(persist ? reply.json()["instruction_message_id"].get<std::string>()
                                         : "none",
                                 R"({"affinity_reason": "REASON"})"));
  const std::string judged = asked_of(server, "judge/one")[0].dump();
  CHECK(judged.contains("对方：换套衣服"));
  CHECK(judged.contains("换了条裙子"));
  CHECK(asked_of(server, "say/one").empty());
  CHECK(server.text(std::string(kStreak)) == "2");
}

// On a date the relationship is the inviting session's, whose events are not judged; once the date
// is over there is nothing to revise.
TEST_CASE("image_edit::on_a_date", "[db]") {
  bool over = false;
  SECTION("under way") {}
  SECTION("over") { over = true; }
  const std::string date = std::format(
      R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('00000000-0000-0000-0000-0000000000d6', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'activity');
WITH event AS (
  INSERT INTO engine.persona_events (instance_id, event_key, kind, started_at, ends_at)
  VALUES ('00000000-0000-0000-0000-0000000000b1', 'date', 'date', now() - interval '2 hours',
          now() + interval '{} hours') RETURNING id)
INSERT INTO engine.activities (session_id, sub_session_id, event_id, duration, place, content)
SELECT '00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000d6', id, 'short',
       'park', 'a walk' FROM event;
UPDATE engine.chat_messages SET session_id = '00000000-0000-0000-0000-0000000000d6';
)",
      over ? -1 : 1);
  ProviderServer server(script({
                            answers("edit/one", kWritten),
                            answers("say/one", "新造型来啦"),
                            answers("judge/one", kVerdict),
                        }),
                        kWholeTurn, std::string(kPictures) + date);
  const std::string path = path_of("d6", "f1");
  const Reply judged =
      server.post(path, turn_user(), R"({"instruction":"换套衣服","evaluate_affinity":true})");
  if (over) {
    CHECK(judged.status == 409);
    CHECK(judged.body == R"({"code":"activity_ended","message":"this date has ended",)"
                         R"("user_message":"这次约会已经结束"})");
    CHECK(server.asked().empty());
    CHECK(parsed(server, kStored).empty());
    return;
  }
  REQUIRE(judged.status == 200);
  constexpr std::string_view kUnjudged = R"({"eval_skip_reason": "activity"})";
  server.until(kEvents, event_of("none", kUnjudged));
  CHECK(server.text(std::string(kStreak)) == "2");
  const Reply turn =
      server.post(path, turn_user(),
                  R"({"instruction":"再换一套","persist_instruction":true,"reply_with_text":1})");
  REQUIRE(turn.status == 200);
  server.until(
      kEvents,
      std::format("{};{}", event_of("none", kUnjudged),
                  event_of(turn.json()["instruction_message_id"].get<std::string>(), kUnjudged)));
  // One row, the inviting session's.
  CHECK(server.text(std::string(kStreak)) == "0");
  CHECK(asked_of(server, "judge/one").empty());
}

TEST_CASE("image_edit::the_order_of_refusals", "[db]") {
  // Each request has every fault after the one it is refused for.
  constexpr std::string_view kBad = R"({"instruction":" ","aspect_ratio":"2:1"})";
  constexpr std::string_view kSound = R"({"instruction":"a"})";
  const auto conflict = [](std::string_view what) {
    return error_body("conflict", std::format("conflict: {}", what));
  };
  const auto not_found = [](std::string_view what) {
    return error_body("not_found", std::format("not found: {}", what));
  };
  struct Case {
    std::string path;
    std::string body;
    unsigned status;
    std::string answer;
  };
  std::string most;
  for (int i = 0; i < 4096; ++i) {
    most += "字";
  }
  const auto invalid = [](std::string_view what) {
    return error_body("unprocessable", std::format("unprocessable: {}", what));
  };
  const ProviderServer off(script({}), "[tasks.chat_companion]\nmodel = \"m\"\n", kPictures);
  const std::vector<Case> cases{
      {
          .path = path_of("dd", "f1"),
          .body = R"({"instruction":" ","character":"x"})",
          .status = 403,
          .answer =
              R"({"code":"byoc_forbidden","message":"byoc is not enabled on this deployment",)"
              R"("user_message":"请求无效"})",
      },
      {
          .path = path_of("dd", "f1"),
          .body = std::string(kBad),
          .status = 404,
          .answer = not_found("session not found"),
      },
      {
          .path = path_of("d7", "f1"),
          .body = std::string(kBad),
          .status = 409,
          .answer = conflict("wrong_channel"),
      },
      {
          .path = path_of("d1", "ff"),
          .body = std::string(kBad),
          .status = 404,
          .answer = not_found("no such message"),
      },
      {
          .path = path_of("d1", "f3"),
          .body = std::string(kBad),
          .status = 409,
          .answer = conflict("not an image turn"),
      },
      {
          .path = path_of("d1", "f2"),
          .body = std::string(kBad),
          .status = 409,
          .answer = conflict("source image turn has no originating user message"),
      },
      {
          .path = edit_path(),
          .body = std::string(kBad),
          .status = 422,
          .answer = invalid("instruction must not be blank"),
      },
      {
          .path = edit_path(),
          .body = std::format(R"({{"instruction":"{}字","aspect_ratio":"2:1"}})", most),
          .status = 422,
          .answer = invalid("instruction exceeds 4096 chars"),
      },
      {
          .path = edit_path(),
          .body = R"({"instruction":"a","aspect_ratio":"2:1","reply_with_text":2})",
          .status = 422,
          .answer = invalid("unsupported aspect_ratio"),
      },
      {
          .path = edit_path(),
          .body = R"({"instruction":"a","reply_with_text":1.1})",
          .status = 422,
          .answer = invalid("reply_with_text must be within [0, 1]"),
      },
      {
          .path = edit_path(),
          .body = R"({"instruction":"a","reply_with_text":-0.1})",
          .status = 422,
          .answer = invalid("reply_with_text must be within [0, 1]"),
      },
      {
          .path = edit_path(),
          .body = std::format(R"({{"instruction":"{}"}})", most),
          .status = 501,
          .answer =
              error_body("not_implemented",
                         "not implemented: no image composer is configured on this deployment"),
      },
  };
  for (const Case& c : cases) {
    INFO(c.answer);
    const Reply reply = off.post(c.path, turn_user(), c.body);
    CHECK(reply.status == c.status);
    CHECK(reply.body == c.answer);
  }
  CHECK(
      off.post(edit_path(), eros::store::testing::id("00000000-0000-0000-0000-0000000000c2"), kBad)
          .status == 403);
  CHECK(off.post(edit_path(), turn_user(),
                 R"({"instruction":"a","prompt_traits":[{"tag":"","text":"x"}]})")
            .status == 400);
  for (const std::string_view body : {
           R"({})",
           R"({"instruction":"a","persist_instruction":null})",
           R"({"instruction":"a","reply_with_text":"1"})",
           R"({"instruction":"a","style":"oil"})",
       }) {
    INFO(body);
    CHECK(off.post(path_of("dd", "f1"), turn_user(), body).status == 422);
  }

  ProviderServer server(script({}), kEditor, kPictures);
  const auto one = server.slots()->try_acquire(turn_user(), 3);
  const auto two = server.slots()->try_acquire(turn_user(), 3);
  const auto three = server.slots()->try_acquire(turn_user(), 3);
  const Reply crowded = server.post(edit_path(), turn_user(), kSound);
  CHECK(crowded.status == 429);
  CHECK(crowded.body ==
        error_body("too_many_requests", "too many requests: per-user in-flight cap reached"));
  CHECK(server.asked().empty());
  CHECK(parsed(server, kPainted).empty());
}

// An edit ends with its client, as a future that is dropped: nothing of it is stored.
TEST_CASE("image_edit::a_client_that_leaves", "[db]") {
  Value slow = answers("edit/one", kWritten);
  slow["respond"]["delay_ms"] = 5000;
  ProviderServer server(script({slow}), kEditor, kPictures);
  const auto client = server.send(edit_path(), turn_user(), R"({"instruction":"换套衣服"})");
  REQUIRE(server.asked_of(1));
  CHECK(!server.slots()->try_acquire(turn_user(), 1));
  client->close();
  CHECK(server.slots_free(turn_user()));
  CHECK(parsed(server, kPainted).empty());
  CHECK(parsed(server, kStored).empty());
}

TEST_CASE("image_edit::a_card_of_her_own", "[db]") {
  std::array<std::uint8_t, 32> key{};
  key.fill(7);
  auto env = std::make_shared<Env>();
  env->byoc_caller_secret = "byoc-0123456789abcdef0123456789abcdef";
  ProviderServer server(script({answers("edit/one", "subject")}), kEditor,
                        std::string(kPictures) + R"(
INSERT INTO engine.persona_instances (id, owner_uid, byoc_key) VALUES
  ('00000000-0000-0000-0000-0000000000b5', '00000000-0000-0000-0000-0000000000c1',
   decode(repeat('07', 32), 'hex'));
UPDATE engine.chat_sessions SET instance_id = '00000000-0000-0000-0000-0000000000b5'
WHERE id = '00000000-0000-0000-0000-0000000000d1';
)",
                        env);
  const std::string secret = "x-byoc-caller-secret: byoc-0123456789abcdef0123456789abcdef\r\n";
  const std::string carded =
      std::format(R"({{"instruction":"a","character":"{}"}})",
                  seal(key, card_json("Mira", "p", Value::parse(R"({"appearance":"RED HAIR"})"))));
  const Reply without = server.post(edit_path(), turn_user(), R"({"instruction":"a"})");
  CHECK(without.status == 400);
  CHECK(without.body.contains("character is required for a BYOC instance"));
  CHECK(server.post(edit_path(), turn_user(), carded).status == 403);
  CHECK(server.asked().empty());
  const Reply reply = server.post(edit_path(), turn_user(), carded, secret);
  REQUIRE(reply.status == 200);
  CHECK(reply.json()["composed_prompt"] ==
        encoded(std::format("{}\nRED HAIR\nsubject", style_preset(StyleKey::Realistic))));
  CHECK(server.asked()[0]["messages"][1]["content"].get<std::string>().starts_with(
      "[人物外观]\nRED HAIR\n"));
}
