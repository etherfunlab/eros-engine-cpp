// SPDX-License-Identifier: MIT
// The output filter's judgment of a rewrite, and a burst that sends the reply through it: what the
// user is shown, what is stored, and what happens when the filter fails.
#include "byok.hpp"
#include "pipeline/burst.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/output_filter.hpp"
#include "support/fake_provider.hpp"
#include "support/filter_turn.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"

#include "eros/core/json.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/types.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/system/error_code.hpp>
#include <boost/system/system_error.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace core = eros::core;
namespace pipeline = eros::server::pipeline;
using core::Value;
using eros::llm::failure::AttemptFailure;
using eros::llm::failure::GatewayError;
using eros::llm::failure::GatewayKind;
using eros::llm::failure::UpstreamAttempt;
using eros::llm::model_config::FilterTiming;
using eros::llm::model_config::ResolvedOutputFilter;
using eros::server::testing::fails;
using eros::server::testing::FilterTurn;
using eros::server::testing::Piece;
using eros::server::testing::script;
using eros::server::testing::slow_write;
using eros::server::testing::streams;
using eros::server::testing::turn_message;
using eros::server::testing::turn_session;
using eros::server::testing::unwrap;
using eros::store::testing::must;
using pipeline::BurstInputs;
using pipeline::BurstOutcome;
using pipeline::ProtocolFrame;
using Texts = std::vector<std::string>;

// Both longer than the 120 characters the refusal scan holds back.
constexpr std::string_view kRewrite =
    "The rain had stopped by the time she put the kettle on, and the street below was full of "
    "people folding their umbrellas and laughing at nothing much.";
constexpr std::string_view kSecondRewrite =
    "By the river the lamps were lit one after the other, and she counted them as she walked, "
    "slowly, until there were no more of them left to count.";

// `chat/m` replies; `filter/one`, then `filter/two`, rewrite.
constexpr std::string_view kChain = R"(
[tasks.chat_companion]
model = "chat/m"
output_filter = true

[tasks.chat_output_filter]
model = "filter/one"
fallback = ["filter/two"]
filter_prompt = "REWRITE"
)";

constexpr std::string_view kOneFilter = R"(
[tasks.chat_companion]
model = "chat/m"
output_filter = true

[tasks.chat_output_filter]
model = "filter/one"
filter_prompt = "REWRITE"
)";

Value whole(std::string_view model, std::string_view text) {
  return streams(model, {{.text = std::string(text)}});
}

// Sends the rewrite, and then breaks off.
Value breaks_off(std::string_view model) {
  return streams(model,
                 {{.text = std::string(kRewrite)}, {.text = "", .finish = "content_filter"}});
}

ResolvedOutputFilter filter_of(const FilterTurn& turn) {
  return unwrap(turn.state().model_config->resolve_output_filter(std::nullopt));
}

BurstInputs inputs(const FilterTurn& turn, ResolvedOutputFilter filter) {
  eros::llm::openrouter::ChatRequest req;
  req.model = "chat/m";
  req.messages = {{.role = "user", .content = "hello"}};
  req.task = "chat_companion";
  return {
      .state = turn.state(),
      .session_id = turn_session(),
      .user_message_id = turn_message(),
      .plan_action = core::ActionType::ReplyText,
      .req = std::move(req),
      .chain = {},
      .display_override = std::nullopt,
      .trait_tags = {},
      .tier = std::nullopt,
      .memory_scope = core::MemoryScope_default(),
      .affinity_scope = core::AffinityScope(),
      .filter = std::move(filter),
  };
}
BurstInputs inputs(const FilterTurn& turn) { return inputs(turn, filter_of(turn)); }

// A message as the user saw it.
struct Bubble {
  ProtocolFrame::Meta meta;
  std::string text;
  int deltas = 0;
  ProtocolFrame::Done done;
};

struct Burst {
  std::vector<ProtocolFrame> frames;
  std::optional<BurstOutcome> outcome;

  // The messages in order; the frames must be nothing else.
  [[nodiscard]] std::vector<Bubble> bubbles() const {
    std::vector<Bubble> out;
    bool open = false;
    for (const ProtocolFrame& frame : frames) {
      if (const auto* meta = std::get_if<ProtocolFrame::Meta>(&frame.value)) {
        if (open) {
          FAIL("a message starts inside another");
        }
        open = true;
        out.push_back({.meta = *meta, .text = "", .deltas = 0, .done = {}});
        continue;
      }
      REQUIRE(open);
      Bubble& bubble = out.back();
      if (const auto* delta = std::get_if<ProtocolFrame::Delta>(&frame.value)) {
        CHECK(delta->message_id == bubble.meta.message_id);
        bubble.text += delta->content;
        ++bubble.deltas;
      } else {
        const auto* done = std::get_if<ProtocolFrame::Done>(&frame.value);
        REQUIRE(done != nullptr);
        CHECK(done->message_id == bubble.meta.message_id);
        bubble.done = *done;
        open = false;
      }
    }
    CHECK_FALSE(open);
    return out;
  }
};

// `in` with the platform's chain of its request.
BurstInputs chained(BurstInputs in) {
  in.chain = eros::server::byok::reply_chain(in.req, nullptr);
  return in;
}

Burst drive(FilterTurn& turn, BurstInputs in) {
  Burst out;
  out.outcome =
      turn.run(pipeline::drive_chat_burst_for(chained(std::move(in)), [&out](ProtocolFrame frame) {
        out.frames.push_back(std::move(frame));
      }));
  return out;
}

Value stored(FilterTurn& turn) {
  return turn.json("SELECT COALESCE(jsonb_agg(to_jsonb(m) ORDER BY sent_at), '[]')::text FROM "
                   "engine.chat_messages m WHERE role = 'assistant'");
}

bool is_superseded(const ProtocolFrame::Done& done) {
  return done.truncated && !done.usage && !done.generation_id && !done.ghost_fallback;
}

// The burst under a sink that ends it once it has been cancelled, as a turn's does.
asio::awaitable<void> guarded(BurstInputs in, pipeline::FrameSink sink) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto cancellation = co_await asio::this_coro::cancellation_state;
  pipeline::FrameSink guard = [&cancellation, &sink](ProtocolFrame frame) {
    if (cancellation.cancelled() != asio::cancellation_type::none) {
      throw boost::system::system_error(asio::error::operation_aborted);
    }
    sink(std::move(frame));
  };
  co_await pipeline::drive_chat_burst_for(chained(std::move(in)), std::move(guard));
}

// The frames of a burst cancelled half a second after the first text of its rewrite.
std::vector<ProtocolFrame> cancelled(FilterTurn& turn) {
  std::vector<ProtocolFrame> frames;
  asio::cancellation_signal cancel;
  asio::steady_timer timer(turn.io());
  bool armed = false;
  pipeline::FrameSink sink = [&](ProtocolFrame frame) {
    if (!armed && std::holds_alternative<ProtocolFrame::Delta>(frame.value)) {
      armed = true;
      timer.expires_after(std::chrono::milliseconds(500));
      timer.async_wait([&cancel](const boost::system::error_code& error) {
        if (!error) {
          cancel.emit(asio::cancellation_type::terminal);
        }
      });
    }
    frames.push_back(std::move(frame));
  };
  auto burst = asio::co_spawn(turn.io(), guarded(inputs(turn), std::move(sink)),
                              asio::bind_cancellation_slot(cancel.slot(), asio::use_future));
  turn.io().restart();
  while (burst.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
    turn.io().run_one();
  }
  CHECK_THROWS_AS(burst.get(), boost::system::system_error);
  return frames;
}

} // namespace

TEST_CASE("output_filter::judges_a_whole_rewrite") {
  using pipeline::filter_output_invalidity;
  const std::string rewrite(kRewrite);
  const std::string late = std::string(120, 'x') + " sorry, i can't";
  CHECK(filter_output_invalidity("抱歉，我无法协助完成您的请求。", std::nullopt) ==
        "refusal_pattern");
  CHECK(filter_output_invalidity("I'M SORRY, BUT I CAN'T. " + rewrite, "stop") ==
        "refusal_pattern");
  CHECK(filter_output_invalidity("As an AI, " + rewrite, std::nullopt) == "refusal_pattern");
  // The dotted capital I is lowercased to two characters, the first of them an `i`.
  CHECK(filter_output_invalidity("As an Aİ, " + rewrite, std::nullopt) == "refusal_pattern");
  CHECK(filter_output_invalidity(late, "stop") == std::nullopt);
  CHECK(filter_output_invalidity(rewrite, "content_filter") == "content_filter");
  CHECK(filter_output_invalidity(rewrite, "length") == std::nullopt);
  // Under 80 characters a refusing verb anywhere is a refusal.
  CHECK(filter_output_invalidity("我无法。", std::nullopt) == "refusal_pattern");
  CHECK(filter_output_invalidity("She CANNOT stay.", std::nullopt) == "refusal_pattern");
  CHECK(filter_output_invalidity("她笑了。", std::nullopt) == "too_short");
  CHECK(filter_output_invalidity(std::string(79, 'x'), std::nullopt) == "too_short");
  CHECK(filter_output_invalidity(std::string(80, 'x'), std::nullopt) == std::nullopt);
}

TEST_CASE("output_filter::a_providers_failure_outranks_the_gateways") {
  const AttemptFailure upstream{
      .value = UpstreamAttempt{.task = "t", .model = "m", .http_status = 529, .message = "busy"},
  };
  const AttemptFailure late = pipeline::filter_timeout_failure("chat_vision", "m");
  CHECK(late == AttemptFailure{.value = GatewayError{.task = "chat_vision",
                                                     .model = "m",
                                                     .kind = GatewayKind::TotalTimeout,
                                                     .message = "filter timeout after 15s"}});
  CHECK(pipeline::failure_pointer(late) == "gateway_error");
  CHECK(pipeline::operation_failure_pointer(std::vector{upstream, late}) == "upstream_error");
  CHECK(pipeline::operation_failure_pointer(std::vector{late}) == "gateway_error");
}

TEST_CASE("output_filter::the_user_sees_the_rewrite", "[db]") {
  const std::string start(kRewrite.substr(0, 60));
  const std::string rest(kRewrite.substr(60));
  FilterTurn turn(script({
                      whole("chat/m", "ORIGINAL"),
                      streams("filter/one", {{.text = "「" + start}, {.text = rest + "」"}}),
                  }),
                  kChain);
  ResolvedOutputFilter filter = filter_of(turn);
  std::string read = "ORIGINAL";
  SECTION("and post-processing the reply") {}
  SECTION("and post-processing too") {
    filter.timing = FilterTiming::BeforeExtract;
    read = kRewrite;
  }
  const Burst burst = drive(turn, inputs(turn, filter));

  const auto bubbles = burst.bubbles();
  REQUIRE(bubbles.size() == 1);
  CHECK(bubbles[0].text == kRewrite);
  CHECK_FALSE(bubbles[0].done.truncated);
  // The generation of the message is the reply's, not the filter's.
  CHECK(bubbles[0].done.generation_id == "gen-chat/m");
  CHECK(must(bubbles[0].done.usage)["total_tokens"] == 2);
  const BurstOutcome& outcome = must(burst.outcome);
  CHECK(outcome.filtered);
  CHECK(outcome.retries_filter == 0);
  REQUIRE(outcome.produced.size() == 1);
  CHECK(outcome.produced[0].full_text == read);

  const Value rows = stored(turn);
  REQUIRE(rows.size() == 1);
  CHECK(rows[0]["content"] == std::string(kRewrite));
  CHECK(rows[0]["pre_filter_content"] == "ORIGINAL");
  CHECK(rows[0]["filter_model"] == "filter/one");
  CHECK(rows[0]["filter_triggers"].is_null());
  CHECK(rows[0]["f_client_msg_id"].get<std::string>().starts_with("f_"));
  CHECK(rows[0]["f_generation_id"] == "gen-filter/one");
  CHECK_FALSE(rows[0]["metadata"].contains("filter_attempts"));
  CHECK(turn.text("SELECT string_agg(task || ' ' || generation_id, ';' ORDER BY generation_id) "
                  "FROM engine.llm_generations") ==
        "chat_companion gen-chat/m;chat_output_filter gen-filter/one");

  const auto requests = turn.provider().requests();
  REQUIRE(requests.size() == 2);
  CHECK(requests[1]["body"]["stream"] == true);
  CHECK(requests[1]["body"]["messages"] == Value::parse(R"([{"role":"system","content":"REWRITE"},
                         {"role":"user","content":"ORIGINAL"}])"));
}

// Each model has a fault of its own; the last is cut by `length`, which is none.
TEST_CASE("output_filter::what_fails_before_any_text_is_not_seen", "[db]") {
  const std::string rewrite(kRewrite);
  FilterTurn turn(script({
                      whole("f/empty", "  "),
                      whole("f/short", "太短了"),
                      whole("f/verb", "我无法。"),
                      streams("f/head", {{.text = "抱歉，我"}, {.text = "无法 " + rewrite}}),
                      streams("f/blocked", {{.text = rewrite, .finish = "content_filter"}}),
                      fails("f/down", 503),
                      streams("f/cut", {{.text = "only the start"}}, "close"),
                      streams("f/length", {{.text = rewrite, .finish = "length"}}),
                  }),
                  kChain);
  ResolvedOutputFilter filter = filter_of(turn);
  filter.model = "f/empty";
  filter.fallback_model = {
      "f/short", "f/verb", "f/head", "f/blocked", "f/down", "f/cut", "f/length",
  };

  std::string shown;
  int superseded = 0;
  pipeline::FilterEvents events;
  events.delta = [&](const std::string& text) { shown += text; };
  events.superseded = [&] { ++superseded; };
  const pipeline::FilterRun run = turn.run(
      pipeline::run_output_filter(turn.state(), turn_session(), filter, "ORIGINAL", events));
  CHECK(superseded == 0);
  CHECK(shown == rewrite);
  CHECK(must(run.served).text == rewrite);
  CHECK(must(run.served).retries == 7);
  CHECK(must(run.served).model == "f/length");
  CHECK(Value(core::Json(run.attempts)) == Value::parse(R"([{"model":"f/empty","reason":"empty"},
                         {"model":"f/short","reason":"too_short"},
                         {"model":"f/verb","reason":"refusal_pattern"},
                         {"model":"f/head","reason":"refusal_pattern"},
                         {"model":"f/blocked","reason":"content_filter"},
                         {"model":"f/down","reason":"upstream_error"},
                         {"model":"f/cut","reason":"gateway_error"}])"));
  // Only the calls that failed are failures; the other answers were given and paid for.
  REQUIRE(run.failures.size() == 2);
  CHECK(std::holds_alternative<UpstreamAttempt>(run.failures[0].value));
  CHECK(std::holds_alternative<GatewayError>(run.failures[1].value));
  CHECK(turn.text("SELECT string_agg(generation_id, ' ' ORDER BY generation_id) FROM "
                  "engine.llm_generations WHERE task = 'chat_output_filter'") ==
        "gen-f/blocked gen-f/cut gen-f/empty gen-f/head gen-f/length gen-f/short gen-f/verb");
}

TEST_CASE("output_filter::a_rewrite_that_breaks_off_is_superseded", "[db]") {
  FilterTurn turn(script({
                      whole("chat/m", "ORIGINAL"),
                      breaks_off("filter/one"),
                      whole("filter/two", kSecondRewrite),
                  }),
                  kChain);
  const Burst burst = drive(turn, inputs(turn));

  const auto bubbles = burst.bubbles();
  REQUIRE(bubbles.size() == 2);
  CHECK(bubbles[0].text == kRewrite);
  CHECK(is_superseded(bubbles[0].done));
  CHECK(bubbles[1].text == kSecondRewrite);
  CHECK_FALSE(bubbles[1].done.truncated);
  CHECK(bubbles[1].meta.message_id != bubbles[0].meta.message_id);
  // The first was not stored, so there is nothing to continue from.
  CHECK_FALSE(bubbles[1].meta.continues_from.has_value());
  CHECK(must(burst.outcome).filtered);
  CHECK(must(burst.outcome).retries_filter == 1);

  const Value rows = stored(turn);
  REQUIRE(rows.size() == 1);
  CHECK(pipeline::ulid_string(eros::store::testing::id(rows[0]["id"].get<std::string>())) ==
        bubbles[1].meta.message_id);
  CHECK(rows[0]["content"] == std::string(kSecondRewrite));
  CHECK(rows[0]["metadata"]["filter_attempts"] ==
        Value::parse(R"([{"model":"filter/one","reason":"content_filter","emitted":true}])"));
  CHECK_FALSE(rows[0]["metadata"].contains("filter_outcome"));
}

TEST_CASE("output_filter::a_connection_cut_after_text_leaves_the_reply_as_it_was", "[db]") {
  FilterTurn turn(script({
                      whole("chat/m", "ORIGINAL"),
                      streams("filter/one", {{.text = std::string(kRewrite)}}, "close"),
                  }),
                  kOneFilter);
  const Burst burst = drive(turn, inputs(turn));

  const auto bubbles = burst.bubbles();
  REQUIRE(bubbles.size() == 2);
  CHECK(bubbles[0].text == kRewrite);
  CHECK(is_superseded(bubbles[0].done));
  CHECK(bubbles[1].text == "ORIGINAL");
  // Some of a rewrite was seen.
  CHECK(must(burst.outcome).filtered);
  CHECK(must(burst.outcome).retries_filter == 0);

  const Value rows = stored(turn);
  REQUIRE(rows.size() == 1);
  CHECK(rows[0]["content"] == "ORIGINAL");
  CHECK(rows[0]["filter_model"].is_null());
  CHECK(rows[0]["metadata"]["filter_outcome"] == "fail_open");
  CHECK(rows[0]["metadata"]["f_client_msg_id"].get<std::string>().starts_with("f_"));
  CHECK(rows[0]["metadata"]["filter_attempts"] ==
        Value::parse(R"([{"model":"filter/one","reason":"gateway_error","emitted":true}])"));
  CHECK(rows[0]["llm_attempts"].is_null());
  REQUIRE(rows[0]["gateway_errors"].size() == 1);
  CHECK(rows[0]["gateway_errors"][0]["task"] == "chat_output_filter");
  CHECK(rows[0]["gateway_errors"][0]["model"] == "filter/one");
}

TEST_CASE("output_filter::a_chain_that_is_down_lets_the_reply_through", "[db]") {
  FilterTurn turn(
      script({whole("chat/m", "ORIGINAL"), fails("filter/one", 503), fails("filter/two", 429)}),
      kChain);
  const Burst burst = drive(turn, inputs(turn));
  const auto bubbles = burst.bubbles();
  REQUIRE(bubbles.size() == 1);
  CHECK(bubbles[0].text == "ORIGINAL");
  CHECK_FALSE(must(burst.outcome).filtered);
  CHECK(must(burst.outcome).failures.size() == 2);
  const Value rows = stored(turn);
  REQUIRE(rows.size() == 1);
  CHECK(rows[0]["metadata"]["filter_outcome"] == "fail_open");
  REQUIRE(rows[0]["llm_attempts"].size() == 2);
  CHECK(rows[0]["llm_attempts"][1]["http_status"] == 429);
}

// One limit covers the request and the whole answer.
TEST_CASE("output_filter::a_model_out_of_time_is_given_up_on", "[db]") {
  Value late;
  bool emitted = true;
  SECTION("it stops in the middle") {
    late = streams("filter/one", {{.text = std::string(kRewrite)}}, "stall");
  }
  SECTION("it never stops for long") {
    const std::vector<Piece> drops(8, {.text = " and on"});
    std::vector<Piece> pieces{{.text = std::string(kRewrite)}};
    pieces.insert(pieces.end(), drops.begin(), drops.end());
    late = streams("filter/one", pieces);
    for (Value& chunk : late["respond"]["chunks"]) {
      chunk["delay_ms"] = 500;
    }
  }
  SECTION("it never begins") {
    late = whole("filter/one", kRewrite);
    late["respond"]["delay_ms"] = 4000;
    emitted = false;
  }
  FilterTurn turn(script({late, whole("filter/two", kSecondRewrite)}), kChain);
  std::string shown;
  int superseded = 0;
  pipeline::FilterEvents events;
  events.delta = [&](const std::string& text) { shown += text; };
  events.superseded = [&] {
    ++superseded;
    shown.clear();
  };
  const pipeline::FilterRun run = turn.run(pipeline::run_output_filter(
      turn.state(), turn_session(), filter_of(turn), "ORIGINAL", events, std::chrono::seconds(2)));
  CHECK(shown == kSecondRewrite);
  CHECK(superseded == (emitted ? 1 : 0));
  CHECK(must(run.served).retries == 1);
  CHECK(run.attempts ==
        std::vector<pipeline::FilterAttemptFailure>{
            {.model = "filter/one", .reason = "gateway_error", .emitted = emitted}});
  CHECK(run.failures ==
        std::vector{pipeline::filter_timeout_failure("chat_output_filter", "filter/one")});
}

TEST_CASE("output_filter::the_trigger_decides", "[db]") {
  FilterTurn turn(script({
                      streams("chat/m", {{.text = "ORIG"}, {.text = "INAL"}}),
                      whole("filter/one", kRewrite),
                  }),
                  kOneFilter);
  ResolvedOutputFilter filter = filter_of(turn);
  std::optional<double> draw;
  Texts tags;
  std::string text = "ORIGINAL";
  int deltas = 1;
  Texts asked{"chat/m"};
  Value triggers;
  SECTION("a draw that fails leaves the reply live") {
    filter.trigger.random = 0.5;
    draw = 0.5;
    deltas = 2;
  }
  SECTION("a trait that is missing does too") {
    filter.trigger.traits = eros::llm::model_config::TraitPredicate{.any = {"soft"}};
    deltas = 2;
  }
  SECTION("a model that is not listed gives a whole reply, unfiltered") {
    filter.trigger.models = Texts{"chat/other"};
  }
  SECTION("all of them hold") {
    filter.trigger.random = 0.5;
    draw = 0.25;
    filter.trigger.traits = eros::llm::model_config::TraitPredicate{.any = {"soft"}};
    tags = {"soft"};
    filter.trigger.models = Texts{"chat/m"};
    text = kRewrite;
    asked = {"chat/m", "filter/one"};
    triggers = Value::parse(
        R"({"random":0.5,"models":["chat/m"],"traits":{"any":["soft"],"when":"present"}})");
  }
  BurstInputs in = inputs(turn, filter);
  in.random_draw = draw;
  in.trait_tags = tags;
  const Burst burst = drive(turn, std::move(in));
  const auto bubbles = burst.bubbles();
  REQUIRE(bubbles.size() == 1);
  CHECK(bubbles[0].text == text);
  CHECK(bubbles[0].deltas == deltas);
  CHECK(turn.asked() == asked);
  CHECK(must(burst.outcome).filtered == (text == kRewrite));
  const Value rows = stored(turn);
  REQUIRE(rows.size() == 1);
  CHECK(rows[0]["filter_triggers"] == triggers);
}

TEST_CASE("output_filter::the_output_rules_come_first", "[db]") {
  const std::string config = std::string(kOneFilter) + R"(
[[tasks.chat_companion.output_regex]]
models = ["chat/m"]
pattern = "\\[[^\\]]*\\]"
replacement = ""
)";
  SECTION("the filter reads what they leave") {
    FilterTurn turn(script({whole("chat/m", "good night[photo]"), whole("filter/one", kRewrite)}),
                    config);
    const Burst burst = drive(turn, inputs(turn));
    CHECK(turn.provider().requests().at(1)["body"]["messages"][1]["content"] == "good night");
    CHECK(must(burst.outcome).produced.at(0).full_text == "good night");
    const Value rows = stored(turn);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0]["content"] == std::string(kRewrite));
    CHECK(rows[0]["pre_filter_content"] == "good night[photo]");
    CHECK(rows[0]["filter_model"] == "filter/one");
    CHECK(rows[0]["filter_triggers"] == Value::parse(R"({"regex":[0]})"));
  }
  SECTION("what they did stands without a rewrite") {
    FilterTurn turn(script({whole("chat/m", "good night[photo]"), fails("filter/one", 503)}),
                    config);
    ResolvedOutputFilter filter = filter_of(turn);
    Texts asked{"chat/m"};
    std::string outcome;
    SECTION("when the filter fails") {
      asked.emplace_back("filter/one");
      outcome = "fail_open";
    }
    SECTION("when the trigger leaves the model out") {
      filter.trigger.models = Texts{"chat/other"};
    }
    const Burst burst = drive(turn, inputs(turn, filter));
    const auto bubbles = burst.bubbles();
    REQUIRE(bubbles.size() == 1);
    CHECK(bubbles[0].text == "good night");
    CHECK(must(burst.outcome).filtered);
    CHECK(turn.asked() == asked);
    const Value rows = stored(turn);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0]["content"] == "good night");
    CHECK(rows[0]["pre_filter_content"] == "good night[photo]");
    CHECK(rows[0]["filter_model"] == "<regex>");
    CHECK(rows[0]["filter_triggers"] == Value::parse(R"({"regex":[0]})"));
    CHECK(rows[0]["f_generation_id"].is_null());
    CHECK(rows[0]["metadata"].value("filter_outcome", "") == outcome);
  }
  SECTION("a reply they leave nothing of is not rewritten") {
    FilterTurn turn(script({whole("chat/m", "[photo]"), whole("filter/one", kRewrite)}), config);
    BurstInputs in = inputs(turn);
    bool ghost = true;
    SECTION("and is a silence") {}
    SECTION("unless a picture follows") {
      in.plan_action = core::ActionType::ReplyTextImage;
      ghost = false;
    }
    const Burst burst = drive(turn, std::move(in));
    const auto bubbles = burst.bubbles();
    REQUIRE(bubbles.size() == 1);
    CHECK(bubbles[0].deltas == 0);
    CHECK(bubbles[0].done.ghost_fallback == ghost);
    CHECK(must(burst.outcome).ghost_fallback == ghost);
    CHECK(must(burst.outcome).filtered);
    CHECK(turn.asked() == Texts{"chat/m"});
    const Value rows = stored(turn);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0]["pre_filter_content"] == "[photo]");
    CHECK(rows[0]["filter_model"] == "<regex>");
    CHECK(rows[0]["metadata"].value("fallback_reason", "") == (ghost ? "regex_strip" : ""));
  }
}

TEST_CASE("output_filter::a_reply_model_given_up_on_is_not_seen", "[db]") {
  const Value silent = streams("chat/m", {{.text = "", .finish = "stop"}});
  SECTION("the next one serves") {
    FilterTurn turn(script({
                        streams("chat/empty", {{.text = "", .finish = "stop"}}),
                        streams("chat/cut", {{.text = "only the", .finish = "length"}}),
                        fails("chat/down", 503),
                        whole("chat/m", "ORIGINAL"),
                        whole("filter/one", kRewrite),
                    }),
                    kOneFilter);
    BurstInputs in = inputs(turn);
    in.req.model = "chat/empty";
    in.req.fallback_model = {"chat/cut", "chat/down", "chat/m"};
    const Burst burst = drive(turn, std::move(in));
    const auto bubbles = burst.bubbles();
    REQUIRE(bubbles.size() == 1);
    CHECK(bubbles[0].text == kRewrite);
    CHECK(must(burst.outcome).retries_chat == 3);
    const Value rows = stored(turn);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0]["llm_attempts"].size() == 1);
  }
  SECTION("the last one is empty") {
    FilterTurn turn(script({fails("chat/down", 503), silent}), kOneFilter);
    BurstInputs in = inputs(turn);
    in.req.model = "chat/down";
    in.req.fallback_model = {"chat/m"};
    const Burst burst = drive(turn, std::move(in));
    const auto bubbles = burst.bubbles();
    REQUIRE(bubbles.size() == 1);
    CHECK(bubbles[0].deltas == 0);
    CHECK(bubbles[0].done.ghost_fallback);
    CHECK(bubbles[0].done.generation_id == "gen-chat/m");
    CHECK(must(burst.outcome).ghost_fallback);
    CHECK(must(burst.outcome).retries_chat == 1);
    CHECK(must(burst.outcome).produced.size() == 1);
    CHECK(stored(turn).at(0)["metadata"]["fallback_reason"] == "empty_completion");
  }
  SECTION("the last one fails") {
    FilterTurn turn(script({fails("chat/m", 503)}), kOneFilter,
                    "UPDATE engine.error_handling_config SET payload = '[\"wait for me\"]';");
    const Burst burst = drive(turn, inputs(turn));
    const auto bubbles = burst.bubbles();
    REQUIRE(bubbles.size() == 1);
    CHECK(bubbles[0].text == "wait for me");
    CHECK_FALSE(bubbles[0].meta.continues_from.has_value());
    const Value rows = stored(turn);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0]["metadata"]["fallback_reason"] == "stream_failure");
    CHECK(rows[0]["continues_from_message_id"].is_null());
  }
  SECTION("the last one fails, and no phrase is stored") {
    FilterTurn turn(script({fails("chat/m", 429)}), kOneFilter,
                    "DELETE FROM engine.error_handling_config;");
    const Burst burst = drive(turn, inputs(turn));
    CHECK_FALSE(burst.outcome.has_value());
    REQUIRE(burst.frames.size() == 1);
    const auto* error = std::get_if<ProtocolFrame::Error>(&burst.frames[0].value);
    REQUIRE(error != nullptr);
    CHECK(error->code == pipeline::StreamErrorCode::RateLimited);
    CHECK(error->message == "all fallback models truncated");
    CHECK(stored(turn).empty());
  }
}

TEST_CASE("output_filter::a_garbled_reply_is_repaired_and_served", "[db]") {
  FilterTurn turn(script({
                      whole("chat/m", "HelloĠthere,ĠmyĠoldĠfriend"),
                      whole("chat/next", "ORIGINAL"),
                      whole("filter/one", kRewrite),
                  }),
                  kOneFilter);
  ResolvedOutputFilter filter = filter_of(turn);
  constexpr std::string_view kRepaired = "Hello there, my old friend";
  bool rewritten = true;
  SECTION("to the filter") {}
  SECTION("to the user when the filter leaves the model out") {
    filter.trigger.models = Texts{"chat/other"};
    rewritten = false;
  }
  BurstInputs in = inputs(turn, filter);
  in.req.fallback_model = {"chat/next"};
  const Burst burst = drive(turn, std::move(in));
  const auto bubbles = burst.bubbles();
  REQUIRE(bubbles.size() == 1);
  CHECK(bubbles[0].text == (rewritten ? kRewrite : kRepaired));
  CHECK_FALSE(bubbles[0].done.truncated);
  CHECK(must(burst.outcome).retries_chat == 0);
  CHECK(must(burst.outcome).produced.at(0).full_text == kRepaired);
  const Value rows = stored(turn);
  REQUIRE(rows.size() == 1);
  if (rewritten) {
    CHECK(turn.provider().requests().at(1)["body"]["messages"][1]["content"] == kRepaired);
    CHECK(rows[0]["pre_filter_content"] == kRepaired);
  } else {
    CHECK(turn.asked() == Texts{"chat/m"});
    CHECK(rows[0]["content"] == kRepaired);
  }
  CHECK_FALSE(rows[0]["metadata"].contains("fallback_reason"));
}

TEST_CASE("output_filter::a_cancelled_burst_sends_nothing_more", "[db]") {
  const Value original = whole("chat/m", "ORIGINAL");
  const Value second = whole("filter/two", kSecondRewrite);
  std::vector<ProtocolFrame> frames;
  SECTION("while a model rewrites") {
    FilterTurn turn(
        script(
            {original, streams("filter/one", {{.text = std::string(kRewrite)}}, "stall"), second}),
        kChain);
    frames = cancelled(turn);
    CHECK(turn.asked() == Texts{"chat/m", "filter/one"});
  }
  SECTION("while the generation of a rewrite that broke off is stored") {
    FilterTurn turn(
        script({original, breaks_off("filter/one"), second}), kChain,
        slow_write("INSERT", "engine.llm_generations", "NEW.task = 'chat_output_filter'"));
    frames = cancelled(turn);
    CHECK(turn.asked() == Texts{"chat/m", "filter/one"});
  }
  SECTION("while the message is stored") {
    FilterTurn turn(script({original, whole("filter/one", kRewrite)}), kChain,
                    slow_write("INSERT", "engine.chat_messages", "NEW.role = 'assistant'"));
    frames = cancelled(turn);
  }
  REQUIRE(frames.size() == 2);
  CHECK(std::holds_alternative<ProtocolFrame::Meta>(frames[0].value));
  CHECK(std::holds_alternative<ProtocolFrame::Delta>(frames[1].value));
}

TEST_CASE("output_filter::a_reply_cancelled_as_it_is_stored_logs_no_failure", "[db]") {
  FilterTurn turn(script({whole("chat/m", "ORIGINAL")}), kOneFilter,
                  slow_write("INSERT", "engine.chat_messages", "NEW.role = 'assistant'"));
  BurstInputs in = inputs(turn);
  in.filter = std::nullopt;
  turn.check_cancelled_in_write(
      pipeline::drive_chat_burst_for(chained(std::move(in)), [](const ProtocolFrame&) {}));
}
