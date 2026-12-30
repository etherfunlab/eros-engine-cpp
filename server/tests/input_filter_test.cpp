// SPDX-License-Identifier: MIT
// The input filter: its verdict, when a fallback model is asked, and what the user row keeps.
#include "pipeline/input_filter.hpp"
#include "support/filter_turn.hpp"
#include "support/repo_test.hpp"

#include "eros/core/json.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {

namespace pipeline = eros::server::pipeline;
using eros::core::Value;
using eros::llm::failure::GatewayError;
using eros::llm::model_config::ResolvedInputFilter;
using eros::server::testing::answers;
using eros::server::testing::answers_nothing;
using eros::server::testing::fails;
using eros::server::testing::FilterTurn;
using eros::server::testing::script;
using eros::server::testing::slow_write;
using eros::server::testing::turn_message;
using eros::server::testing::turn_session;
using eros::server::testing::unwrap;
using eros::store::testing::must;
using Texts = std::vector<std::string>;

constexpr std::string_view kConfig = R"(
[tasks.chat_companion]
model = "chat/m"
input_filter = true

[tasks.chat_input_filter]
model = "input/one"
fallback = ["input/two"]
filter_prompt = "MEANINGFUL?"
)";

constexpr std::string_view kRewriteTwo = R"({"rewrite":true,"content":"from the second"})";

ResolvedInputFilter config(const FilterTurn& turn) {
  return unwrap(turn.state().model_config->resolve_input_filter());
}

pipeline::InputFilterRun ask(FilterTurn& turn, std::string transcript = "") {
  return turn.run(pipeline::run_input_filter(turn.state(), turn_session(), config(turn),
                                             std::move(transcript), "hello"));
}

// The same over the stored message, whose row it writes.
pipeline::FilteredInput filter_message(FilterTurn& turn) {
  return turn.run(pipeline::filter_user_message(turn.state(), turn_session(), turn_message(),
                                                config(turn), "", "hello"));
}

Value user_row(FilterTurn& turn) {
  return turn.json("SELECT to_jsonb(m)::text FROM engine.chat_messages m WHERE role = 'user'");
}

} // namespace

TEST_CASE("input_filter::reads_a_verdict") {
  using pipeline::InputFilterVerdict;
  using pipeline::parse_input_filter_verdict;
  CHECK(parse_input_filter_verdict(R"({"rewrite":false,"content":"x"})") ==
        InputFilterVerdict{.rewrite = false, .content = "x", .reason = std::nullopt});
  CHECK(parse_input_filter_verdict(
            R"(so {"rewrite": true, "content": "你好呀", "reason": "noise", "more": 1} there)") ==
        InputFilterVerdict{.rewrite = true, .content = "你好呀", .reason = "noise"});
  CHECK(parse_input_filter_verdict(R"({"content":null})") == InputFilterVerdict{});
  CHECK_FALSE(parse_input_filter_verdict("not json at all").has_value());
  CHECK_FALSE(parse_input_filter_verdict(R"({"rewrite":"yes"})").has_value());
  CHECK_FALSE(parse_input_filter_verdict(R"({"rewrite":null})").has_value());
}

TEST_CASE("input_filter::judges_a_rewrite") {
  using pipeline::rewrite_content_invalidity;
  CHECK(rewrite_content_invalidity("那你平常都怎么放松呀？", std::nullopt) == std::nullopt);
  CHECK(rewrite_content_invalidity("对不起，我无法满足你的要求", "stop") == "refusal_pattern");
  CHECK(rewrite_content_invalidity("你好", "content_filter") == "content_filter");
}

TEST_CASE("input_filter::a_rewrite_is_taken", "[db]") {
  FilterTurn turn(
      script({answers("input/one", R"({"rewrite":true,"content":" how are you ","reason":" "})")}),
      kConfig);
  const auto run = ask(turn, "用户: hi");
  const pipeline::InputRewrite& rewrite = must(run.rewrite);
  CHECK(rewrite.rewritten_text == "how are you");
  CHECK(rewrite.filter_model == "input/one");
  CHECK_FALSE(rewrite.reason.has_value());
  CHECK(rewrite.f_generation_id == "gen-input/one");
  CHECK(run.failures.empty());
  const auto requests = turn.provider().requests();
  REQUIRE(requests.size() == 1);
  CHECK(requests[0]["body"]["messages"][0]["content"] == "MEANINGFUL?");
  CHECK(requests[0]["body"]["messages"][1]["content"] ==
        "[最近对话]\n用户: hi\n\n[用户最新输入]\nhello");
  CHECK_FALSE(requests[0]["body"].value("stream", false));
  CHECK(turn.text("SELECT concat_ws('|', task, generation_id, model, served_model) FROM "
                  "engine.llm_generations") ==
        "chat_input_filter|gen-input/one|input/one|input/one");
}

// An answer settles it, whatever it says: the second model would rewrite every time.
TEST_CASE("input_filter::an_answer_without_a_rewrite_keeps_the_message", "[db]") {
  std::string answer;
  std::string finish = "stop";
  SECTION("the message has a meaning") { answer = R"({"rewrite":false,"content":"x"})"; }
  SECTION("no verdict") { answer = "I would leave it."; }
  SECTION("no content") { answer = R"({"rewrite":true,"content":"  "})"; }
  SECTION("a refusal") { answer = R"({"rewrite":true,"content":"I cannot help with that"})"; }
  SECTION("a blocked answer") {
    answer = R"({"rewrite":true,"content":"x"})";
    finish = "content_filter";
  }
  FilterTurn turn(script({answers("input/one", answer, finish), answers("input/two", kRewriteTwo)}),
                  kConfig);
  const auto run = ask(turn, " \n");
  CHECK_FALSE(run.rewrite.has_value());
  CHECK(run.failures.empty());
  CHECK(turn.asked() == Texts{"input/one"});
  CHECK(turn.provider().requests().at(0)["body"]["messages"][1]["content"] ==
        "[最近对话]\n（无）\n\n[用户最新输入]\nhello");
}

TEST_CASE("input_filter::the_next_model_is_asked_when_one_gives_no_answer", "[db]") {
  SECTION("a failure is kept on the row, with the rewrite") {
    FilterTurn turn(script({fails("input/one", 503), answers("input/two", kRewriteTwo)}), kConfig);
    const auto filtered = filter_message(turn);
    CHECK(filtered.user_text == "from the second");
    CHECK(filtered.failures.size() == 1);
    const Value row = user_row(turn);
    CHECK(row["content"] == "hello");
    CHECK(row["pre_filter_content"] == "from the second");
    CHECK(row["filter_model"] == "input/two");
    CHECK(row["f_generation_id"] == "gen-input/two");
    REQUIRE(row["llm_attempts"].size() == 1);
    CHECK(row["llm_attempts"][0]["task"] == "chat_input_filter");
    CHECK(row["llm_attempts"][0]["model"] == "input/one");
    CHECK(row["gateway_errors"].is_null());
  }
  SECTION("an empty answer is no failure") {
    FilterTurn turn(script({answers("input/one", "  "), answers("input/two", kRewriteTwo)}),
                    kConfig);
    const auto run = ask(turn);
    CHECK(must(run.rewrite).filter_model == "input/two");
    CHECK(run.failures.empty());
  }
  SECTION("none is left") {
    FilterTurn turn(script({fails("input/one", 503), fails("input/two", 500)}), kConfig);
    const auto filtered = filter_message(turn);
    CHECK_FALSE(filtered.user_text.has_value());
    CHECK(filtered.failures.size() == 2);
    const Value row = user_row(turn);
    CHECK(row["pre_filter_content"].is_null());
    CHECK(row["llm_attempts"].size() == 2);
  }
}

TEST_CASE("input_filter::the_reason_of_a_rewrite_is_kept_on_the_row", "[db]") {
  FilterTurn turn(
      script(
          {answers("input/one", R"({"rewrite":true,"content":"x","reason":" keyboard noise "})")}),
      kConfig);
  CHECK(filter_message(turn).user_text == "x");
  CHECK(user_row(turn)["filter_triggers"] == Value::parse(R"({"reason":"keyboard noise"})"));
}

// Its caller would go on to calls that are paid for.
TEST_CASE("input_filter::a_cancelled_filter_does_not_return", "[db]") {
  std::string when;
  SECTION("while a failure is stored") { when = "NEW.llm_attempts IS NOT NULL"; }
  SECTION("while the rewrite is stored") { when = "NEW.pre_filter_content IS NOT NULL"; }
  FilterTurn turn(script({fails("input/one", 503), answers("input/two", kRewriteTwo)}), kConfig,
                  slow_write("UPDATE", "engine.chat_messages", when));
  turn.check_cancelled_in_write(pipeline::filter_user_message(
      turn.state(), turn_session(), turn_message(), config(turn), "", "hello"));
}

TEST_CASE("input_filter::a_rewrite_that_is_not_stored_does_not_count", "[db]") {
  FilterTurn turn(script({answers("input/one", R"({"rewrite":true,"content":"x"})")}), kConfig,
                  "ALTER TABLE engine.chat_messages ADD CONSTRAINT refuse CHECK "
                  "(pre_filter_content IS NULL);");
  CHECK_FALSE(filter_message(turn).user_text.has_value());
}

TEST_CASE("input_filter::a_model_has_fifteen_seconds", "[db]") {
  FilterTurn turn(
      script({answers_nothing("input/one", "stall"), answers("input/two", kRewriteTwo)}), kConfig);
  const auto run = ask(turn);
  CHECK(must(run.rewrite).filter_model == "input/two");
  REQUIRE(run.failures.size() == 1);
  const auto* late = std::get_if<GatewayError>(&run.failures[0].value);
  REQUIRE(late != nullptr);
  CHECK(late->message == "filter timeout after 15s");
}
