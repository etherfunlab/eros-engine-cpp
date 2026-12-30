// SPDX-License-Identifier: MIT
// The picture composer: what the model is told, how its answer is read, when the next model is
// asked, and what the audit row holds for each way a walk of the chain ends.
#include "pipeline/image_compose.hpp"

#include "abort_on_drop.hpp"
#include "log.hpp"
#include "pipeline/frames.hpp"
#include "routes/views.hpp"
#include "support/filter_turn.hpp"
#include "support/prompt_fixtures.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "timeout.hpp"

#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/repo/image_events.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace core = eros::core;
namespace pipeline = eros::server::pipeline;
using core::Value;
using eros::llm::model_config::ResolvedImagePromptCompose;
using eros::llm::model_config::StyleKey;
using eros::server::AbortOnDrop;
using eros::server::testing::answers;
using eros::server::testing::answers_nothing;
using eros::server::testing::fails;
using eros::server::testing::FilterTurn;
using eros::server::testing::fixture_persona;
using eros::server::testing::rule_for;
using eros::server::testing::script;
using eros::server::testing::turn_session;
using eros::server::testing::turn_user;
using eros::server::testing::unwrap;
using eros::store::repo::image_events::ImageComposeEventInsert;
using eros::store::testing::id;
using pipeline::build_delegated_image_marker;
using pipeline::compose_image_prompt;
using pipeline::compose_inputs_json;
using pipeline::ComposeReply;
using pipeline::ComposeRun;
using pipeline::ComposeSlots;
using pipeline::DelegatedImageMarker;
using pipeline::ImageCompanionContext;
using pipeline::parse_compose_reply;
using pipeline::render_compose_payload;
using Texts = std::vector<std::string>;

constexpr std::string_view kTask = "chat_image_prompt_compose";
constexpr std::string_view kConfig = R"(
[tasks.chat_companion]
model = "chat/m"

[tasks.chat_image_prompt_compose]
model = "draw/one"
fallback = ["draw/two"]
filter_prompt = { b = "COMPOSE" }
temperature = 0.5
max_tokens = 300
)";

core::CompanionPersona looks(std::string_view appearance) {
  core::CompanionPersona persona = fixture_persona();
  persona.genome.art_metadata = Value::object();
  persona.genome.art_metadata["appearance"] = appearance;
  return persona;
}

// A payload of these slots and of no other.
ComposeSlots slots(std::string scene = "在天台", std::string message = "拍张照",
                   StyleKey style = StyleKey::Anime) {
  return {.recent_scene = std::move(scene), .latest_user_msg = std::move(message), .style = style};
}

ResolvedImagePromptCompose composer(const FilterTurn& turn) {
  return unwrap(turn.state().model_config->resolve_image_prompt_compose("b"));
}

asio::awaitable<ComposeRun> compose(const FilterTurn& turn) {
  return pipeline::run_image_prompt_compose(turn.state(), turn_session(), composer(turn), "PAYLOAD",
                                            std::string(kTask));
}

// The row the routes that compose store for `run`: upstream's `image_edit.rs` 787 to 838.
ImageComposeEventInsert event_of(const ComposeRun& run) {
  const pipeline::SplitFailures split = pipeline::split_failures(run.failures);
  ImageComposeEventInsert event{
      .source = "image_edit",
      .user_id = turn_user(),
      .instance_id = id("00000000-0000-0000-0000-0000000000b1"),
      .session_id = turn_session(),
      .status = run.outcome ? "ok" : "exhausted",
      .inputs = compose_inputs_json(looks("银发"), slots()),
      .variant = "b",
      .generation_id = run.last_generation_id,
      .attempts = run.attempts,
      .last_failure = run.last_failure,
      .llm_attempts = pipeline::column_of(split.llm_attempts),
      .gateway_errors = pipeline::column_of(split.gateway_errors),
  };
  if (run.outcome) {
    event.subject = run.outcome->prompt;
    event.caption = run.outcome->caption;
    event.composed_prompt =
        compose_image_prompt(StyleKey::Anime, looks("银发"), run.outcome->prompt);
    event.variant = run.outcome->variant;
    event.generation_id = run.outcome->generation_id;
  }
  return event;
}

// The row of `run`, once stored.
Value stored(FilterTurn& turn, const ComposeRun& run) {
  const auto event_id = turn.run(pipeline::record_compose_event(turn.state().pool, event_of(run)));
  REQUIRE(event_id.has_value());
  Value row = turn.json("SELECT to_jsonb(e)::text FROM engine.chat_images_events e");
  CHECK(row["id"] == unwrap(event_id).to_string());
  return row;
}

std::string generations(FilterTurn& turn) {
  return turn.text("SELECT COALESCE(string_agg(concat_ws('|', generation_id, task, session_id), "
                   "',' ORDER BY generation_id), '') FROM engine.llm_generations");
}

asio::awaitable<void> sleep(std::chrono::milliseconds wait) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  asio::steady_timer timer(executor, wait);
  co_await timer.async_wait(asio::use_awaitable);
}

} // namespace

TEST_CASE("image_compose::the_payload_of_a_bare_picture") {
  CHECK(render_compose_payload(looks("freckled"),
                               {
                                   .recent_scene = "  ",
                                   .latest_user_msg = "",
                                   .style = StyleKey::Realistic,
                                   .aspect_ratio = "3:4",
                               }) ==
        "[人物外观]\nfreckled\n\n[此刻穿着]\n（无）\n\n[身体状态]\n（无）\n\n[最近场景]\n（无）\n\n"
        "[对方最新消息]\n（无）\n\n[风格]\nrealistic\n\n[画幅]\n3:4");
  const std::string empty = render_compose_payload(looks(" "), slots("", ""));
  CHECK(empty.starts_with("[人物外观]\n（无）\n\n"));
  CHECK(empty.ends_with("[风格]\nanime\n\n[画幅]\n（未指定）"));
  CHECK(render_compose_payload(fixture_persona(), slots("", "")) == empty);
  // The scene and the message keep the white space around them.
  CHECK(render_compose_payload(looks("x"), slots(" 在天台\n", " 拍张照 "))
            .contains("[最近场景]\n 在天台\n\n\n[对方最新消息]\n 拍张照 \n\n"));
}

TEST_CASE("image_compose::every_section_in_its_place") {
  ComposeSlots full = slots();
  full.style = StyleKey::SemiRealistic;
  full.aspect_ratio = "9:16";
  full.clothing = " 红色旗袍 ";
  full.body_state = " 1 支烟 ";
  full.current_state = " 短途旅游 ";
  full.place = " 在火车上 ";
  full.last_place = " 在地铁上 ";
  full.partner_gender = " 男性 ";
  full.intimacy = " [亲密]\n拥抱 ";
  full.companion = ImageCompanionContext{
      .name = "阿哲",
      .appearance = " 短发，高个 ",
      .personality = " ",
      .speaker_name = "小美",
  };
  CHECK(render_compose_payload(looks(" 银发 "), full) ==
        "[人物外观]\n银发\n\n[此刻穿着]\n红色旗袍\n\n[同框人物]\n阿哲：短发，高个；（无）\n"
        "这张图里有两个人：小美 和 阿哲。\n\n[身体状态]\n1 支烟\n\n[此刻状态]\n短途旅游\n\n"
        "[此刻所在]\n在火车上\n\n[刚才所在]\n在地铁上\n\n[对方]\n男性\n\n[亲密]\n拥抱\n\n"
        "[最近场景]\n在天台\n\n[对方最新消息]\n拍张照\n\n[风格]\nsemi_realistic\n\n[画幅]\n9:16");

  // A blank optional slot is no slot.
  ComposeSlots blank = slots();
  for (auto* slot : {
           &blank.clothing,
           &blank.body_state,
           &blank.current_state,
           &blank.place,
           &blank.last_place,
           &blank.partner_gender,
           &blank.intimacy,
       }) {
    *slot = "  ";
  }
  CHECK(render_compose_payload(looks("x"), blank) == render_compose_payload(looks("x"), slots()));
}

TEST_CASE("image_compose::the_inputs_are_the_slots_themselves") {
  CHECK(compose_inputs_json(fixture_persona(), slots(" s ", " m ")) == Value::parse(R"({
    "appearance":"","clothing":"","body_state":"","current_state":"","place":"","last_place":"",
    "partner_gender":"","intimacy":"","recent_scene":"s","latest_user_msg":"m","style":"anime",
    "aspect_ratio":""})"));
  ComposeSlots full = slots("", "", StyleKey::Realistic);
  full.aspect_ratio = " 3:4 ";
  full.clothing = " 红色旗袍 ";
  full.body_state = " 1 支烟 ";
  full.current_state = " 洗澡中 ";
  full.place = " 在火车上 ";
  full.last_place = " 在地铁上 ";
  full.partner_gender = " 女性 ";
  full.intimacy = " 拥抱 ";
  full.companion = ImageCompanionContext{
      .name = "阿哲",
      .appearance = " 短发 ",
      .personality = std::nullopt,
      .speaker_name = "小美",
  };
  CHECK(compose_inputs_json(looks(" 银发 "), full) == Value::parse(R"({
    "appearance":"银发","clothing":"红色旗袍","body_state":"1 支烟","current_state":"洗澡中",
    "place":"在火车上","last_place":"在地铁上","partner_gender":"女性","intimacy":"拥抱",
    "recent_scene":"","latest_user_msg":"","style":"realistic","aspect_ratio":" 3:4 ",
    "companion":{"name":"阿哲","appearance":"短发","personality":""}})"));
}

TEST_CASE("image_compose::reads_an_answer") {
  using Case = std::pair<std::string_view, ComposeReply>;
  const std::vector<Case> cases{
      {
          R"({"prompt":" on a rooftop at dusk ","caption":" 在天台看夕阳 "})",
          {.prompt = "on a rooftop at dusk", .caption = "在天台看夕阳"},
      },
      {
          "Sure! Here you go:\n"
          "{\"prompt\":\"a selfie in a cafe\",\"caption\":\"咖啡店自拍\"}\nHope that helps.",
          {.prompt = "a selfie in a cafe", .caption = "咖啡店自拍"},
      },
      {"```json\n{\"prompt\":\"x {y}\"}\n```", {.prompt = "x {y}", .caption = std::nullopt}},
      {R"({"prompt":"x","caption":"   "})", {.prompt = "x", .caption = std::nullopt}},
      {R"({"prompt":"x","caption":null,"mood":1})", {.prompt = "x", .caption = std::nullopt}},
      {R"({"prompt":"  ","caption":"c"})", {.prompt = "", .caption = "c"}},
      // serde reads a struct from its fields in order too.
      {R"(["x","c"])", {.prompt = "x", .caption = "c"}},
      // Neither JSON nor holding any that fits: the text is the prompt.
      {
          "  a windswept portrait on the cliffs  ",
          {.prompt = "a windswept portrait on the cliffs", .caption = std::nullopt},
      },
      {R"({"subject":"x"})", {.prompt = R"({"subject":"x"})", .caption = std::nullopt}},
      {R"({"prompt":null})", {.prompt = R"({"prompt":null})", .caption = std::nullopt}},
      {
          R"({"prompt":"x","caption":7})",
          {.prompt = R"({"prompt":"x","caption":7})", .caption = std::nullopt},
      },
      {R"({"prompt":"x")", {.prompt = R"({"prompt":"x")", .caption = std::nullopt}},
      {R"("x")", {.prompt = R"("x")", .caption = std::nullopt}},
      {" ", {.prompt = "", .caption = std::nullopt}},
  };
  for (const auto& [raw, expected] : cases) {
    INFO(raw);
    CHECK(parse_compose_reply(raw) == expected);
  }
}

TEST_CASE("image_compose::the_drawn_prompt") {
  const std::string realistic(eros::llm::model_config::style_preset(StyleKey::Realistic));
  CHECK(compose_image_prompt(StyleKey::Realistic, looks(" 银发 "), " on a rooftop ") ==
        realistic + "\n银发\non a rooftop");
  CHECK(compose_image_prompt(StyleKey::Realistic, looks("  "), "x") == realistic + "\nx");
  // No subject: a portrait of her.
  CHECK(compose_image_prompt(StyleKey::Realistic, looks("银发"), " ") == realistic + "\n银发");
}

TEST_CASE("image_compose::the_marker_holds_what_there_is") {
  CHECK(build_delegated_image_marker({.subject = ""}) ==
        Value::parse(R"({"prompt":"","image_ref":"face"})"));
  const Value bare = build_delegated_image_marker({
      .subject = "beach",
      .caption = " ",
      .aspect_ratio = "",
      .compose_variant = "",
      .compose_model = "",
      .compose_generation_id = "",
  });
  CHECK(bare == Value::parse(R"({"prompt":"beach","image_ref":"face"})"));
  DelegatedImageMarker full{
      .subject = "beach",
      .image_ref = core::ImageRef::Previous,
      .caption = " 在天台 ",
      .aspect_ratio = "3:4",
      .compose_variant = "b",
      .compose_model = "served/model",
      .compose_generation_id = "gen-xyz",
      .compose_event_id = id("00000000-0000-0000-0000-0000000000f1"),
      .edit_of = id("00000000-0000-0000-0000-0000000000f2"),
  };
  full.companion = eros::server::routes::ImageCompanion{
      .member_session_id = id("00000000-0000-0000-0000-0000000000f3"),
      .instance_id = id("00000000-0000-0000-0000-0000000000f4"),
  };
  CHECK(build_delegated_image_marker(full) == Value::parse(R"({
    "prompt":"beach","image_ref":"previous","caption":" 在天台 ","aspect_ratio":"3:4",
    "compose_variant":"b","compose_model":"served/model","compose_generation_id":"gen-xyz",
    "compose_event_id":"00000000-0000-0000-0000-0000000000f1",
    "edit_of":"00000000-0000-0000-0000-0000000000f2",
    "companion":{"member_session_id":"00000000-0000-0000-0000-0000000000f3",
                 "instance_id":"00000000-0000-0000-0000-0000000000f4"}})"));
}

TEST_CASE("image_compose::an_answer_is_stored_as_ok", "[db]") {
  FilterTurn turn(
      script({
          answers("draw/one", "Here:\n```json\n{\"prompt\":\"she leans on the counter\","
                              "\"caption\":\"厨房里的她\"}\n```"),
      }),
      kConfig);
  const ComposeRun run = turn.run(compose(turn));
  const auto outcome = unwrap(run.outcome);
  CHECK(outcome.prompt == "she leans on the counter");
  CHECK(outcome.caption == "厨房里的她");
  CHECK(outcome.model == "draw/one");
  CHECK(outcome.generation_id == "gen-draw/one");
  CHECK(outcome.variant == "b");
  CHECK(run.last_failure == std::nullopt);
  CHECK(run.last_generation_id == std::nullopt);

  const Value row = stored(turn, run);
  CHECK(row["status"] == "ok");
  CHECK(row["source"] == "image_edit");
  CHECK(row["subject"] == "she leans on the counter");
  CHECK(row["caption"] == "厨房里的她");
  CHECK(row["composed_prompt"] ==
        std::string(eros::llm::model_config::style_preset(StyleKey::Anime)) +
            "\n银发\nshe leans on the counter");
  CHECK(row["variant"] == "b");
  CHECK(row["generation_id"] == "gen-draw/one");
  CHECK(row["attempts"] == 1);
  CHECK(row["last_failure"].is_null());
  CHECK(row["llm_attempts"].is_null());
  CHECK(row["gateway_errors"].is_null());
  CHECK(row["inputs"]["recent_scene"] == "在天台");
  CHECK(generations(turn) ==
        "gen-draw/one|chat_image_prompt_compose|00000000-0000-0000-0000-0000000000d1");

  const auto requests = turn.provider().requests();
  REQUIRE(requests.size() == 1);
  const Value& body = requests[0]["body"];
  CHECK(body["messages"] == Value::parse(R"([{"role":"system","content":"COMPOSE"},
                                             {"role":"user","content":"PAYLOAD"}])"));
  CHECK(body["temperature"] == 0.5);
  CHECK(body["max_tokens"] == 300);
  CHECK_FALSE(body.contains("models"));
  CHECK_FALSE(body.contains("response_format"));
  CHECK_FALSE(body.contains("user"));
  CHECK_FALSE(body.contains("session_id"));
}

TEST_CASE("image_compose::the_model_is_the_one_that_served", "[db]") {
  // The second of the chain answers, so the model asked is not the task's first one either.
  Value answer = answers("draw/two", "x");
  Value& body = answer["respond"]["body"];
  std::string model;
  std::string recorded;
  SECTION("as the provider names it") {
    body["model"] = "served/model";
    model = "served/model";
    recorded = "served/model|served/model";
  }
  SECTION("or the one asked, when it names none") {
    body.erase("model");
    model = "draw/two";
    // The generation's row holds only what the provider said.
    recorded = "none|none";
  }
  FilterTurn turn(script({fails("draw/one", 503), answer}), kConfig);
  const ComposeRun run = turn.run(compose(turn));
  CHECK(unwrap(run.outcome).model == model);
  CHECK(turn.text("SELECT COALESCE(model, 'none') || '|' || COALESCE(served_model, 'none') "
                  "FROM engine.llm_generations") == recorded);
}

TEST_CASE("image_compose::the_next_model_is_asked_after_any_failure", "[db]") {
  Value first;
  std::size_t llm_attempts = 0;
  std::size_t gateway_errors = 0;
  SECTION("the model is down") {
    first = fails("draw/one", 503);
    llm_attempts = 1;
  }
  SECTION("a cut connection") {
    first = answers_nothing("draw/one", "close");
    gateway_errors = 1;
  }
  SECTION("an empty answer") { first = answers("draw/one", " \n"); }
  SECTION("an empty prompt") { first = answers("draw/one", R"({"prompt":" ","caption":"c"})"); }
  FilterTurn turn(script({first, answers("draw/two", "a windswept portrait")}), kConfig);
  const ComposeRun run = turn.run(compose(turn));
  const auto outcome = unwrap(run.outcome);
  CHECK(outcome.prompt == "a windswept portrait");
  CHECK(outcome.caption == std::nullopt);
  // A failure before the answer is kept, though the run is a success.
  CHECK(run.failures.size() == llm_attempts + gateway_errors);
  const Value row = stored(turn, run);
  CHECK(row["status"] == "ok");
  CHECK(row["attempts"] == 2);
  CHECK(row["last_failure"].is_null());
  CHECK(row["generation_id"] == "gen-draw/two");
  CHECK(row["caption"].is_null());
  CHECK(row["llm_attempts"].size() == llm_attempts);
  CHECK(row["gateway_errors"].size() == gateway_errors);
}

TEST_CASE("image_compose::an_exhausted_chain_says_why", "[db]") {
  Value one = fails("draw/one", 529);
  Value two;
  std::string last_failure;
  Value generation;
  std::size_t llm_attempts = 1;
  std::size_t gateway_errors = 0;
  SECTION("the last model answered nothing") {
    two = answers("draw/two", " ");
    last_failure = "empty";
    generation = "gen-draw/two";
  }
  SECTION("the last model wrote no prompt") {
    two = answers("draw/two", R"({"prompt":""})");
    last_failure = "empty_prompt";
    generation = "gen-draw/two";
  }
  SECTION("an answer before a failure is not the last one") {
    one = answers("draw/one", "");
    two = fails("draw/two", 503);
    last_failure = "upstream_error";
  }
  SECTION("a providers failure outranks a cut connection") {
    two = answers_nothing("draw/two", "close");
    last_failure = "upstream_error";
    gateway_errors = 1;
  }
  SECTION("only the gateway failed") {
    one = answers_nothing("draw/one", "close");
    two = answers_nothing("draw/two", "close");
    last_failure = "gateway_error";
    llm_attempts = 0;
    gateway_errors = 2;
  }
  FilterTurn turn(script({one, two}), kConfig);
  const ComposeRun run = turn.run(compose(turn));
  CHECK_FALSE(run.outcome.has_value());
  CHECK(run.last_failure == last_failure);
  CHECK(turn.asked() == Texts{"draw/one", "draw/two"});
  const Value row = stored(turn, run);
  CHECK(row["status"] == "exhausted");
  CHECK(row["attempts"] == 2);
  CHECK(row["last_failure"] == last_failure);
  CHECK(row["generation_id"] == generation);
  CHECK(row["subject"].is_null());
  CHECK(row["caption"].is_null());
  CHECK(row["composed_prompt"].is_null());
  CHECK(row["llm_attempts"].size() == llm_attempts);
  CHECK(row["gateway_errors"].size() == gateway_errors);
}

TEST_CASE("image_compose::a_model_has_fifteen_seconds", "[db]") {
  FilterTurn turn(script({answers_nothing("draw/one", "stall"), answers("draw/two", "a dog")}),
                  kConfig);
  const ComposeRun run = turn.run(compose(turn));
  CHECK(unwrap(run.outcome).prompt == "a dog");
  CHECK(stored(turn, run)["gateway_errors"] ==
        Value::parse(R"([{"task":"chat_image_prompt_compose","model":"draw/one",
                          "kind":"total_timeout","message":"filter timeout after 15s"}])"));
}

TEST_CASE("image_compose::a_generation_that_is_not_stored_is_not_named", "[db]") {
  FilterTurn turn(script({answers("draw/one", "a dog")}), kConfig,
                  "ALTER TABLE engine.llm_generations ADD CONSTRAINT refuse CHECK (task = '');");
  const ComposeRun run = turn.run(compose(turn));
  CHECK(unwrap(run.outcome).generation_id == std::nullopt);
  CHECK(stored(turn, run)["generation_id"].is_null());
}

TEST_CASE("image_compose::a_lost_event_costs_the_link_alone", "[db]") {
  FilterTurn turn(script({}), kConfig);
  std::ostringstream logged;
  std::ostringstream errors;
  eros::server::log::init([](std::string_view) { return std::optional<std::string>{}; }, logged,
                          errors);
  const auto said = [&](std::string_view line) {
    return (logged.str() + errors.str()).contains(line);
  };
  const ComposeRun nothing;
  ImageComposeEventInsert refused = event_of(nothing);
  refused.source = "not_a_real_source";
  const auto lost = turn.run(pipeline::record_compose_event(turn.state().pool, std::move(refused)));
  CHECK(lost == std::nullopt);
  CHECK(said("chat_images_events: audit write failed error="));

  auto connection = turn.run(turn.state().pool.acquire()).value();
  REQUIRE(turn.run(eros::store::execute_script(
      *connection, "BEGIN; LOCK TABLE engine.chat_images_events IN SHARE MODE")));
  const auto start = std::chrono::steady_clock::now();
  CHECK(turn.run(pipeline::record_compose_event(turn.state().pool, event_of(nothing))) ==
        std::nullopt);
  CHECK(std::chrono::steady_clock::now() - start >= std::chrono::seconds(2));
  CHECK(said("chat_images_events: audit write timed out"));
  REQUIRE(turn.run(eros::store::execute_script(*connection, "ROLLBACK")));
}

TEST_CASE("image_compose::a_cancelled_call_stops_at_once", "[db]") {
  FilterTurn turn(script({answers_nothing("draw/one", "stall"), answers("draw/two", "a dog")}),
                  kConfig);
  const auto start = std::chrono::steady_clock::now();
  CHECK_FALSE(turn.run(eros::server::timeout(std::chrono::milliseconds(700), compose(turn))));
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
  // The chain did not move on, and nothing was stored.
  CHECK(turn.asked() == Texts{"draw/one"});
  CHECK(generations(turn).empty());
}

// A composer started beside a reply that then fails: the picture has nobody to go to.
TEST_CASE("image_compose::a_dropped_composer_leaves_no_row", "[db]") {
  Value slow;
  Value body = answers("draw/one", "a dog")["respond"]["body"];
  slow["chunks"] = Value::array();
  slow["chunks"].push_back(Value{{"data", body.dump()}, {"delay_ms", 1500}});
  slow["headers"]["content-type"] = "application/json";
  FilterTurn turn(script({rule_for("draw/one", slow)}), kConfig);
  const auto start_and_leave = [](const FilterTurn& owner, bool join) -> asio::awaitable<bool> {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto executor = co_await asio::this_coro::executor;
    AbortOnDrop<ComposeRun> pending(executor, compose(owner));
    co_await sleep(std::chrono::milliseconds(700));
    if (!join) {
      co_return false;
    }
    const auto run = co_await pending.join();
    co_return run.has_value() && run->outcome.has_value();
  };
  CHECK_FALSE(turn.run(start_and_leave(turn, false)));
  turn.run(sleep(std::chrono::milliseconds(1500)));
  CHECK(turn.asked() == Texts{"draw/one"});
  CHECK(generations(turn).empty());

  // The same call, waited for.
  CHECK(turn.run(start_and_leave(turn, true)));
  CHECK(generations(turn).starts_with("gen-draw/one|"));
}
