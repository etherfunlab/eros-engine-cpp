// SPDX-License-Identifier: MIT
// The describe of a picture the user sent: what counts as one, when the next model is asked, and
// the event row every picture leaves.
#include "pipeline/turn.hpp"
#include "pipeline/vision.hpp"
#include "support/filter_turn.hpp"
#include "support/provider_app.hpp"

#include "eros/core/json.hpp"

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace {

namespace pipeline = eros::server::pipeline;
using eros::core::Value;
using eros::server::testing::answers;
using eros::server::testing::answers_nothing;
using eros::server::testing::fails;
using eros::server::testing::FilterTurn;
using eros::server::testing::script;
using eros::server::testing::slow_write;
using eros::server::testing::turn_message;
using eros::server::testing::turn_session;
using eros::server::testing::turn_user;
using eros::server::testing::unwrap;

constexpr std::string_view kConfig = R"(
[tasks.chat_companion]
model = "chat/m"

[tasks.chat_vision]
model = "vision/one"
fallback = ["vision/two"]
filter_prompt = "DESCRIBE"
)";

pipeline::PictureMessage picture(std::string caption) {
  return {
      .user_id = turn_user(),
      .session_id = turn_session(),
      .user_message_id = turn_message(),
      .image_url = "https://example.test/cat.png",
      .caption = std::move(caption),
  };
}

pipeline::turn::UserImage describe(FilterTurn& turn, std::string caption = " look ") {
  return turn.run(pipeline::describe_picture(turn.state(), picture(std::move(caption))));
}

// The one event row.
Value event(FilterTurn& turn) {
  return turn.json("SELECT to_jsonb(e)::text FROM engine.chat_vision_events e");
}

Value metadata(FilterTurn& turn) {
  return turn.json("SELECT COALESCE(metadata, 'null'::jsonb)::text FROM engine.chat_messages WHERE "
                   "role = 'user'");
}

} // namespace

TEST_CASE("vision::reads_and_judges_a_description") {
  using pipeline::image_vision_invalidity;
  using pipeline::ImageVision;
  using pipeline::parse_image_vision;
  const ImageVision cat{
      .description = "a cat",
      .ocr_text = "hi",
      .people = std::nullopt,
      .scene = std::nullopt,
  };
  CHECK(parse_image_vision(R"({"description":"a cat","ocr_text":"hi","people":null})") == cat);
  CHECK(parse_image_vision(R"(noise {"description":"a cat","ocr_text":"hi"} tail)") == cat);
  CHECK_FALSE(parse_image_vision(R"({"ocr_text":"hi"})").has_value());
  CHECK_FALSE(parse_image_vision(R"({"description":null})").has_value());
  CHECK(image_vision_invalidity(cat, "stop") == std::nullopt);
  CHECK(image_vision_invalidity(cat, "content_filter") == "content_filter");
  ImageVision other = cat;
  other.description = " ";
  CHECK(image_vision_invalidity(other, std::nullopt) == "blank_description");
  CHECK(image_vision_invalidity(other, "content_filter") == "content_filter");
  other.description = "对不起，我无法满足你的要求";
  CHECK(image_vision_invalidity(other, std::nullopt) == "refusal_pattern");
}

TEST_CASE("vision::a_picture_is_described", "[db]") {
  FilterTurn turn(script({answers("vision/one", R"({"description":"a cat","people":"none"})")}),
                  kConfig);
  const Value vision =
      Value::parse(R"({"description":"a cat","ocr_text":null,"people":"none","scene":null})");
  CHECK(describe(turn).described == vision);
  const Value stored = metadata(turn);
  CHECK(stored.size() == 3);
  CHECK(stored["vision"] == vision);
  CHECK(stored["vision_model"] == "vision/one");
  CHECK(stored["vision_generation_id"] == "gen-vision/one");
  const Value row = event(turn);
  CHECK(row["status"] == "ok");
  CHECK(row["user_id"] == turn_user().to_string());
  CHECK(row["message_id"] == turn_message().to_string());
  CHECK(row["image_url"] == "https://example.test/cat.png");
  CHECK(row["vision"] == vision);
  CHECK(row["generation_id"] == "gen-vision/one");
  CHECK(row["attempts"] == 1);
  CHECK(row["last_failure"].is_null());
  CHECK(row["llm_attempts"].is_null());
  const auto requests = turn.provider().requests();
  REQUIRE(requests.size() == 1);
  CHECK(requests[0]["body"]["messages"] ==
        Value::parse(R"([{"role":"system","content":"DESCRIBE"},{"role":"user","content":[
          {"type":"text","text":"look"},
          {"type":"image_url","image_url":{"url":"https://example.test/cat.png"}}]}])"));
  CHECK(turn.text("SELECT task FROM engine.llm_generations") == "chat_vision");
}

TEST_CASE("vision::the_next_model_is_asked_after_any_failure", "[db]") {
  Value first;
  bool down = false;
  SECTION("the model is down") {
    first = fails("vision/one", 503);
    down = true;
  }
  SECTION("an empty answer") { first = answers("vision/one", " "); }
  SECTION("no description") { first = answers("vision/one", "a dog, I think"); }
  SECTION("a refusal") { first = answers("vision/one", R"({"description":"As an AI, no."})"); }
  FilterTurn turn(script({first, answers("vision/two", R"({"description":"a dog"})")}), kConfig);
  CHECK(unwrap(describe(turn, "  ").described)["description"] == "a dog");
  const Value row = event(turn);
  CHECK(row["status"] == "ok");
  CHECK(row["attempts"] == 2);
  CHECK(row["last_failure"].is_null());
  CHECK(row["generation_id"] == "gen-vision/two");
  CHECK(row["llm_attempts"].is_null() != down);
  // A blank caption is not sent; the client asks in its own words.
  CHECK(turn.provider().requests().at(0)["body"]["messages"][1]["content"][0]["text"] ==
        "请描述这张图片的内容。");
}

TEST_CASE("vision::an_exhausted_chain_says_why", "[db]") {
  Value one = fails("vision/one", 529);
  Value two;
  std::string last_failure = "upstream_error";
  Value generation;
  SECTION("the last model answered") {
    two = answers("vision/two", "no idea");
    last_failure = "unparseable";
    generation = "gen-vision/two";
  }
  SECTION("an answer before a failure is not the last one") {
    one = answers("vision/one", R"({"description":""})");
    two = fails("vision/two", 503);
  }
  SECTION("a providers failure outranks a cut connection") {
    two = answers_nothing("vision/two", "close");
  }
  FilterTurn turn(script({one, two}), kConfig);
  CHECK_FALSE(describe(turn).described.has_value());
  CHECK(metadata(turn).is_null());
  const Value row = event(turn);
  CHECK(row["status"] == "exhausted");
  CHECK(row["attempts"] == 2);
  CHECK(row["last_failure"] == last_failure);
  CHECK(row["generation_id"] == generation);
  CHECK(row["vision"].is_null());
  CHECK(row["llm_attempts"].size() == 1);
}

TEST_CASE("vision::a_picture_without_a_vision_task_leaves_its_event", "[db]") {
  FilterTurn turn(script({}), eros::server::testing::kOneModel);
  CHECK_FALSE(describe(turn).described.has_value());
  CHECK(turn.asked().empty());
  const Value row = event(turn);
  CHECK(row["status"] == "not_configured");
  CHECK(row["attempts"] == 0);
  CHECK(row["last_failure"].is_null());
}

TEST_CASE("vision::a_description_that_is_not_stored_is_not_known", "[db]") {
  FilterTurn turn(script({answers("vision/one", R"({"description":"a cat"})")}), kConfig,
                  "ALTER TABLE engine.chat_messages ADD CONSTRAINT refuse CHECK "
                  "(metadata IS NULL);");
  CHECK_FALSE(describe(turn).described.has_value());
  // The event has it all the same.
  CHECK(event(turn)["status"] == "ok");
}

TEST_CASE("vision::a_cancelled_description_does_not_return", "[db]") {
  std::string slow;
  SECTION("while it is stored") {
    slow = slow_write("UPDATE", "engine.chat_messages", "NEW.metadata IS NOT NULL");
  }
  SECTION("while its event is") {
    slow = slow_write("INSERT", "engine.chat_vision_events", "true");
  }
  FilterTurn turn(script({answers("vision/one", R"({"description":"a cat"})")}), kConfig, slow);
  turn.check_cancelled_in_write(pipeline::describe_picture(turn.state(), picture("look")));
}

TEST_CASE("vision::a_model_has_fifteen_seconds", "[db]") {
  FilterTurn turn(script({
                      answers_nothing("vision/one", "stall"),
                      answers("vision/two", R"({"description":"a cat"})"),
                  }),
                  kConfig);
  CHECK(unwrap(describe(turn).described)["description"] == "a cat");
  CHECK(event(turn)["gateway_errors"] ==
        Value::parse(R"([{"task":"chat_vision","model":"vision/one","kind":"total_timeout",
                          "message":"filter timeout after 15s"}])"));
}
