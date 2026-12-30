// SPDX-License-Identifier: MIT
// What a finished turn leaves behind: the count of her relationship's turns, the memories, the
// judge's verdict and the feeling clause, over a migrated database and the fake provider.
#include "app_state.hpp"
#include "config/env.hpp"
#include "log.hpp"
#include "pipeline/affinity_turn.hpp"
#include "pipeline/post_process.hpp"
#include "pipeline/turn.hpp"
#include "prompt/action.hpp"
#include "prompt/holiday.hpp"
#include "prompt/prompt.hpp"
#include "support/app_test.hpp"
#include "support/fake_provider.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/affinity_fwd.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/persona.hpp"
#include "eros/store/repo/scan_state.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <memory>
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
using core::ActionResponse;
using core::ActionType;
using core::AffinityLine;
using core::UserAction;
using core::Uuid;
using core::Value;
using eros::llm::testing::FakeProvider;
using eros::server::AppState;
using eros::server::testing::provider_state;
using eros::server::testing::run_until_done;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;
using pipeline::AffinityVerdict;

constexpr std::string_view kMessage = "00000000-0000-0000-0000-0000000000e1";
constexpr std::string_view kSession = "00000000-0000-0000-0000-0000000000d1";
constexpr std::string_view kUser = "00000000-0000-0000-0000-0000000000c1";
constexpr std::string_view kInstance = "00000000-0000-0000-0000-0000000000b1";

constexpr std::string_view kModels = R"(
[tasks.chat_companion]
model = "fake/primary"
[tasks.affinity_evaluation]
model = "fake/judge"
)";
constexpr std::string_view kModelsWithSummary = R"(
[tasks.chat_companion]
model = "fake/primary"
[tasks.affinity_evaluation]
model = "fake/judge"
[tasks.affinity_summary]
model = "fake/summary"
)";
constexpr std::string_view kModelsWithFallback = R"(
[tasks.affinity_evaluation]
model = "fake/judge"
fallback = "fake/second"
)";

// The judge's answer that moves trust and warmth, and one that moves nothing.
constexpr std::string_view kMoved =
    R"({"warmth":3,"trust":{"grade":2,"direction":"up"},"patience":2,"reason":"kind words"})";
constexpr std::string_view kNeutral = R"({"warmth":2,"patience":2,"reason":"nothing much"})";

// An answer with `content` from `model`; without a generation id when `generation` is empty.
Value answer(std::string_view model, std::string_view content, std::string_view generation) {
  Value body = Value::object();
  if (!generation.empty()) {
    body["id"] = generation;
  }
  body["model"] = model;
  body["choices"] = Value::array();
  body["choices"].push_back(Value::object());
  body["choices"][0]["message"] = Value::object();
  body["choices"][0]["message"]["role"] = "assistant";
  body["choices"][0]["message"]["content"] = content;
  body["choices"][0]["finish_reason"] = "stop";
  body["usage"] = Value::parse(R"({"prompt_tokens":7,"completion_tokens":3,"total_tokens":10})");
  return body;
}

// The rule that answers `model` with `respond` for every call.
Value rule(std::string_view model, Value respond) {
  Value out = Value::parse(R"({"match":{},"times":100})");
  out["match"]["model"] = model;
  out["respond"] = std::move(respond);
  return out;
}

Value answering(std::string_view model, std::string_view content, std::string_view generation) {
  Value respond = Value::object();
  respond["body"] = answer(model, content, generation);
  return rule(model, std::move(respond));
}

Value script(const std::vector<Value>& rules) {
  Value out = Value::parse(R"({"rules":[]})");
  for (const Value& one : rules) {
    out["rules"].push_back(one);
  }
  return out;
}

Value judged(std::string_view content) {
  return script({
      answering("fake/judge", content, "gen-judge"),
      answering("fake/summary", R"({"clause":" she warms to him "})", "gen-summary"),
  });
}

Value down(std::string_view model) {
  return rule(
      model,
      Value::parse(R"({"openrouter_error":{"status":503,"code":503,"message":"no provider"}})"));
}

// The turn's row and its session's affinity, as the stream leaves them before post-processing.
std::string turn_rows() {
  return std::format(
      "INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES ('{0}', "
      "'{1}', 'user', 'x', '2026-12-01T23:30:00Z'); INSERT INTO engine.companion_affinity "
      "(session_id, user_id, instance_id) VALUES ('{1}', '{2}', '{3}');",
      kMessage, kSession, kUser, kInstance);
}

template <class T> asio::awaitable<T> on_strand(asio::awaitable<T> task) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  co_return co_await asio::co_spawn(asio::make_strand(executor), std::move(task),
                                    asio::use_awaitable);
}

core::ActionPlan plan_of(ActionType type) {
  return {
      .action_type = type,
      .reply_style = core::ReplyStyle::Neutral,
      .affinity_deltas = core::AffinityDeltas(),
      .energy_cost = 0.0,
      .context_hints = {},
      .reply_mode = std::nullopt,
      .nudges = core::TurnNudges(),
      .clothing = std::nullopt,
      .image_caption = std::nullopt,
      .image_ref = core::ImageRef::Face,
      .aspect_ratio = std::nullopt,
      .action_response = std::nullopt,
      .refusal_free = false,
  };
}

core::Event user_event(std::string_view content, std::optional<UserAction> action = std::nullopt) {
  core::Event::UserMessage message{};
  message.content = content;
  message.message_id = id(kMessage);
  message.action = std::move(action);
  return core::Event{std::move(message)};
}

class Turn {
public:
  explicit Turn(const Value& rules, std::string_view models = kModels, std::string_view sql = "")
      : provider_(rules),
        pool_(run_until_done(io_, seeded_pool(database_.url(), turn_rows() + std::string(sql)))),
        state_(provider_state(pool_, provider_, models)) {
    eros::server::log::init([](std::string_view) { return std::optional<std::string>{}; }, logged_,
                            errors_);
  }

  // The inputs of a turn that answered `content` with `reply`.
  pipeline::PostProcessInputs inputs(std::string_view content, std::string_view reply) {
    const auto persona =
        run_until_done(io_, eros::store::repo::persona::load_companion(pool_, id(kInstance)));
    pipeline::PostProcessInputs in{
        .state = state_,
        .session_id = id(kSession),
        .user_id = id(kUser),
        .instance_id = id(kInstance),
        .persona = must(persona.value()),
        .event = user_event(content),
        .plan = plan_of(ActionType::ReplyText),
        .produced = {},
        .user_locale = eros::server::holiday::UserLocale(),
        .secretary = std::nullopt,
        .reaction = std::nullopt,
    };
    if (!reply.empty()) {
      in.produced.push_back({
          .message_id = id("00000000-0000-0000-0000-0000000000e2"),
          .full_text = std::string(reply),
      });
    }
    return in;
  }

  void run(pipeline::PostProcessInputs in) {
    run_until_done(io_, on_strand(pipeline::run_with(std::move(in))));
  }
  void run(std::string_view content, std::string_view reply) { run(inputs(content, reply)); }

  pipeline::AffinityEval evaluate(std::chrono::seconds limit) {
    const auto affinity =
        run_until_done(io_, eros::store::repo::affinity::load(pool_, id(kSession)));
    return run_until_done(io_, on_strand(pipeline::evaluate_affinity(
                                   state_, id(kSession), "Aria", must(affinity.value()), "hello",
                                   "hi there", std::nullopt, limit)));
  }

  std::string text(std::string sql) {
    return run_until_done(io_, scalar<std::string>(pool_, std::move(sql)));
  }
  void sql(std::string script) { run_until_done(io_, run_script(pool_, std::move(script))); }

  // The one event's type, generation, reasons and numbers of failures.
  std::string event() {
    return text("SELECT concat_ws('|', event_type, COALESCE(generation_id, '-'), "
                "jsonb_strip_nulls(jsonb_build_object('affinity_reason', "
                "context->'affinity_reason', 'eval_skip_reason', context->'eval_skip_reason')), "
                "COALESCE(jsonb_array_length(llm_attempts), 0), "
                "COALESCE(jsonb_array_length(gateway_errors), 0)) FROM "
                "engine.companion_affinity_events");
  }
  std::string generations() {
    return text("SELECT COALESCE(string_agg(concat_ws(':', task, generation_id, model), ',' ORDER "
                "BY task), '') FROM engine.llm_generations");
  }
  std::string count(std::string_view table) {
    return text(std::format("SELECT count(*)::text FROM engine.{}", table));
  }

  [[nodiscard]] std::string models_asked() const {
    std::string out;
    for (const Value& request : provider_.requests()) {
      if (request["path"] == "/api/v1/chat/completions") {
        out += request["body"]["model"].get<std::string>() + " ";
      }
    }
    return out;
  }
  [[nodiscard]] const FakeProvider& provider() const { return provider_; }
  [[nodiscard]] std::string log() const { return logged_.str(); }
  asio::io_context& io() { return io_; }
  const eros::store::Pool& pool() { return pool_; }

private:
  std::ostringstream logged_;
  std::ostringstream errors_;
  TestDatabase database_;
  FakeProvider provider_;
  asio::io_context io_;
  eros::store::Pool pool_;
  AppState state_;
};

} // namespace

TEST_CASE("post_process::parse_affinity_eval") {
  const auto parse = pipeline::parse_affinity_eval;
  CHECK(
      parse(
          R"({"warmth":3,"trust":{"grade":1,"direction":"up"},"intimacy":{"grade":3,"direction":"up"},"intrigue":{"grade":0,"direction":"up"},"tension":{"grade":1,"direction":"down"},"patience":2,"reason":"暖"})") ==
      AffinityVerdict{.grades = {.trust = 1, .intrigue = 0, .intimacy = 3, .tension = -1},
                      .levels = {.warmth = 3, .patience = 2},
                      .reason = "暖"});
  // Slips that can only mean one thing are read; so are integers written as floats.
  CHECK(
      parse(
          R"({"warmth":"3","trust":{"grade":"2"},"intimacy":{"direction":"down"},"patience":" 2 ","reason":"x"})") ==
      AffinityVerdict{.grades = {.trust = 2, .intrigue = 0, .intimacy = 0, .tension = 0},
                      .levels = {.warmth = 3, .patience = 2},
                      .reason = "x"});
  CHECK(parse(R"({"warmth":2.0,"trust":{"grade":1e0,"direction":" down "}})") ==
        AffinityVerdict{.grades = {.trust = -1, .intrigue = 0, .intimacy = 0, .tension = 0},
                        .levels = {.warmth = 2, .patience = std::nullopt},
                        .reason = ""});
  // An omitted or null level holds, and an omitted or null grade is nought.
  const AffinityVerdict held{
      .grades = {.trust = 1, .intrigue = 0, .intimacy = 0, .tension = 0},
      .levels = {.warmth = std::nullopt, .patience = std::nullopt},
      .reason = "x",
  };
  CHECK(parse(R"({"trust":{"grade":1,"direction":"up"},"reason":"x"})") == held);
  CHECK(
      parse(
          R"({"warmth":null,"patience":null,"trust":{"grade":1,"direction":null},"tension":{"grade":null},"reason":"x","more":1})") ==
      held);
  // The JSON may stand in a fenced block or in prose.
  CHECK(parse("```json\n{\"trust\":{\"grade\":1},\"reason\":\"x\"}\n```") == held);
  CHECK(parse("Here it is: {\"trust\":{\"grade\":1},\"reason\":\"x\"} as asked") == held);
}

// One malformed value rejects the whole verdict, its reason with it.
TEST_CASE("post_process::parse_affinity_eval_rejects_malformed_answers") {
  for (
      const char* raw : {
          R"({"trust":{"grade":5,"direction":"up"},"intimacy":{"grade":1,"direction":"up"},"reason":"x"})",
          R"({"trust":{"grade":-1,"direction":"up"},"reason":"x"})",
          R"({"trust":{"grade":1.5,"direction":"up"},"reason":"x"})",
          R"({"trust":{"grade":1,"direction":"sideways"},"reason":"x"})",
          R"({"trust":{"grade":1,"direction":"UP"},"reason":"x"})",
          R"({"trust":{"grade":true,"direction":"up"},"reason":"x"})",
          R"({"trust":{"grade":1,"direction":2},"reason":"x"})",
          R"({"trust":2,"reason":"x"})",
          R"({"trust":null,"reason":"x"})",
          R"({"trust":{"grade":"","direction":"up"},"reason":"x"})",
          R"({"warmth":5,"trust":{"grade":2,"direction":"up"},"reason":"x"})",
          R"({"warmth":0,"reason":"x"})",
          R"({"warmth":1.5,"reason":"x"})",
          R"({"warmth":true,"reason":"x"})",
          R"({"patience":{"grade":2},"reason":"x"})",
          R"({"patience":"abc","reason":"x"})",
          R"({"patience":"NaN","reason":"x"})",
          R"({"patience":2,"reason":null})",
          R"({"patience":2,"patience":2,"reason":"x"})",
          R"({"patience":2,"reason":"x")",
          "not json at all",
          "",
      }) {
    INFO(raw);
    CHECK(pipeline::parse_affinity_eval(raw) == AffinityVerdict{});
  }
}

TEST_CASE("post_process::parse_affinity_summary") {
  CHECK(pipeline::parse_affinity_summary(R"({"clause":" she smiles "})") == "she smiles");
  CHECK(pipeline::parse_affinity_summary("```json\n{\"clause\":\"a\"}\n```") == "a");
  for (const char* raw : {R"({"clause":"  "})", R"({"clause":1})", R"({"text":"a"})", "a"}) {
    CHECK(pipeline::parse_affinity_summary(raw) == std::nullopt);
  }
}

TEST_CASE("post_process::the_gate_of_the_evaluation") {
  using enum ActionType;
  const auto skip = pipeline::eval_skip_reason;
  CHECK(skip(ReplyText, 4, false, false) == std::nullopt);
  CHECK(skip(ReplyText, 3, false, false) == "short_user_msg");
  CHECK(skip(ReplyText, 3, true, false) == "short_user_msg");
  CHECK(skip(ReplyText, 3, false, true) == std::nullopt);
  CHECK(skip(ReplyText, 3, true, true) == "empty_assistant");
  CHECK(skip(ReplyImage, 9, true, false) == "empty_assistant");
  CHECK(skip(Proactive, 9, false, false) == "proactive");
  CHECK(skip(Ghost, 0, true, true) == "ghost");
  CHECK(skip(ProductQa, 9, false, false) == "product_qa");

  const auto line = pipeline::affinity_eval_text;
  CHECK(line(ReplyText, " hi ", std::nullopt) == " hi ");
  CHECK(line(ReplyText, " ", "a cat").empty());
  CHECK(line(ReplyImage, "", " a cat ") == "a cat");
  CHECK(line(ReplyTextImage, "", std::nullopt) == "[发送了一张照片]");
  CHECK(line(ReplyImage, "", " ") == "[发送了一张照片]");
  CHECK(line(ReplyTextImage, "look", "a cat") == "look");

  CHECK(pipeline::build_affinity_context("", std::nullopt) == Value::object());
  CHECK(pipeline::build_affinity_context("why", "ghost") ==
        Value::parse(R"({"affinity_reason":"why","eval_skip_reason":"ghost"})"));

  CHECK_FALSE(pipeline::movement_turn({}, {}));
  CHECK_FALSE(pipeline::movement_turn({}, {.warmth = 2, .patience = 2}));
  CHECK(pipeline::movement_turn({}, {.warmth = 1, .patience = std::nullopt}));
  CHECK(pipeline::movement_turn({}, {.warmth = std::nullopt, .patience = 3}));
  CHECK(pipeline::movement_turn({.trust = 0, .intrigue = 0, .intimacy = 0, .tension = -1}, {}));
}

TEST_CASE("post_process::tier_drop_for") {
  using core::Setting;
  core::ActionPlan refused = plan_of(ActionType::ReplyText);
  refused.action_response = ActionResponse::Refuse;
  const auto drops = [](const core::Event& event, const core::ActionPlan& plan,
                        Setting setting = Setting::Modern) {
    const auto lines = pipeline::tier_drop_for(event, plan, core::Worlds{setting});
    return std::vector<AffinityLine>(lines.begin(), lines.end());
  };
  const auto lines_of = [](const UserAction& action) {
    const auto lines = core::refusal_lines(action);
    return std::vector<AffinityLine>(lines.begin(), lines.end());
  };
  const UserAction kiss{UserAction::Kiss{}};
  CHECK(drops(user_event("", kiss), refused) == lines_of(kiss));
  CHECK_FALSE(lines_of(kiss).empty());
  CHECK(drops(user_event("hello"), refused).empty());
  CHECK(drops(core::Event{core::Event::AppOpen{}}, refused).empty());
  CHECK(drops(user_event("", kiss), plan_of(ActionType::ReplyText)).empty());
  core::ActionPlan accepted = refused;
  accepted.action_response = ActionResponse::Accept;
  CHECK(drops(user_event("", kiss), accepted).empty());
  core::ActionPlan by_period = refused;
  by_period.refusal_free = true;
  CHECK(drops(user_event("", kiss), by_period).empty());

  // What her world has no such thing for costs nothing.
  for (const UserAction& action :
       {UserAction{UserAction::Strip{}}, UserAction{UserAction::AskStrip{}}}) {
    CHECK(drops(user_event("", action), refused, Setting::Unclothed).empty());
    CHECK(drops(user_event("", action), refused) == lines_of(action));
    CHECK_FALSE(lines_of(action).empty());
  }
  const UserAction toilet{UserAction::ToiletTogether{}};
  CHECK(drops(user_event("", toilet), refused, Setting::NoToilets).empty());
  CHECK(drops(user_event("", toilet), refused, Setting::Fantasy) == lines_of(toilet));
}

TEST_CASE("post_process::first_turn_writes_upstream_rows", "[db]") {
  Turn turn(judged(kMoved));
  turn.run("hello there", "hi, you");

  CHECK(turn.text("SELECT concat_ws('|', instance_id, pending_turns, scanned_through_at = "
                  "'2026-12-01T23:29:59.999999Z', user_timezone IS NULL) FROM "
                  "engine.relationship_scan_state") == std::format("{}|1|t|t", kInstance));
  // Without the user's time zone the first meeting is on the UTC day.
  CHECK(turn.text("SELECT concat_ws('|', occurred_on, kind, realm, summary, source, dedup_key) "
                  "FROM engine.relationship_journal WHERE kind = 'first_meet'") ==
        "2026-12-01|first_meet|real|你们第一次聊天|engine|first_meet");
  CHECK(turn.text("SELECT string_agg(concat_ws('|', content, session_id, user_id, "
                  "COALESCE(instance_id::text, '-'), vector_dims(embedding), category IS NULL, "
                  "metadata IS NULL), ';' ORDER BY instance_id NULLS LAST) FROM "
                  "engine.companion_memories") ==
        std::format("用户：hello there|{0}|{1}|{2}|512|t|t;hello there|{0}|{1}|-|512|t|t", kSession,
                    kUser, kInstance));
  CHECK(turn.event() == R"(message|gen-judge|{"affinity_reason": "kind words"}|0|0)");
  CHECK(turn.text("SELECT concat_ws('|', a.trust > 0, a.warmth_grade, a.patience_grade, "
                  "e.user_message_id = '" +
                  std::string(kMessage) +
                  "', (e.state_after->>'trust')::float8 = a.trust) FROM engine.companion_affinity "
                  "a JOIN engine.companion_affinity_events e ON e.affinity_id = a.id") ==
        "t|3|2|t|t");
  CHECK(turn.generations() == "affinity_evaluation:gen-judge:fake/judge");
  CHECK(turn.text("SELECT concat_ws('|', session_id, usage->>'total_tokens') FROM "
                  "engine.llm_generations") == std::format("{}|10", kSession));
  // The summary has no section here, so the turn that moved keeps its clause.
  CHECK(turn.models_asked() == "fake/judge ");
  CHECK(turn.text("SELECT (feeling_clause IS NULL)::text FROM engine.companion_affinity") ==
        "true");
  INFO(turn.log());
  CHECK_FALSE(turn.log().contains("WARN"));
}

// The numbers upstream's 3.0.3 image leaves for these verdicts on a session's first turn. A new row
// holds the column defaults; the write recomputes the endpoints before its event records them, one
// unit in the last place away.
TEST_CASE("post_process::a_first_verdict_is_scored_as_upstream_scores_it", "[db]") {
  constexpr std::string_view kState =
      "SELECT concat_ws('|', {0}->>'warmth', {0}->>'trust', {0}->>'intrigue', {0}->>'intimacy', "
      "{0}->>'tension', {0}->>'patience', {0}->>'bond', {0}->>'chemistry') FROM "
      "engine.companion_affinity_events";
  const auto column = [&](Turn& turn, std::string_view name) {
    return turn.text(std::vformat(kState, std::make_format_args(name)));
  };
  const std::string row =
      "SELECT concat_ws('|', warmth, trust, intrigue, intimacy, tension, patience) FROM "
      "engine.companion_affinity";
  const std::string fresh = "0.2435897435897436|0.0|0.0|0.0|0.0|0.2435897435897436|0.0|0.0";
  SECTION("graded") {
    Turn turn(judged(
        R"({"warmth":3,"trust":{"grade":1,"direction":"up"},"intrigue":{"grade":2,"direction":"up"},"intimacy":{"grade":0,"direction":"up"},"tension":{"grade":1,"direction":"up"},"patience":3,"reason":"x"})"));
    CHECK(turn.text(row) == "0.24358974358974358|0|0|0|0|0.24358974358974358");
    turn.run("hello there", "hi");
    CHECK(column(turn, "state_before") == fresh);
    CHECK(column(turn, "state_after") ==
          "0.49400000000000005|0.0786|0.1572|0.0|0.0266|0.5476410256410256|0.1179|0.0133");
    CHECK(column(turn, "effective_deltas") ==
          "0.25041025641025644|0.0786|0.1572|0.0|0.0266|0.30405128205128196");
    CHECK(turn.text(row) == "0.49400000000000005|0.0786|0.1572|0|0.0266|0.5476410256410256");
    CHECK(turn.text("SELECT context->>'boost_warmth' FROM engine.companion_affinity_events") ==
          "0.7410000000000001");
  }
  SECTION("the rule alone") {
    Turn turn(judged(kNeutral));
    auto in = turn.inputs("hello there", "hi");
    in.plan.affinity_deltas.intrigue = 0.02;
    turn.run(std::move(in));
    CHECK(column(turn, "state_before") == fresh);
    CHECK(column(turn, "state_after") ==
          "0.2435897435897436|0.0|0.02|0.0|0.0|0.24615384615384617|0.01|0.0");
    CHECK(turn.text("SELECT effective_deltas->>'patience' FROM "
                    "engine.companion_affinity_events") == "0.002564102564102555");
  }
}

TEST_CASE("post_process::short_message_skips_evaluation", "[db]") {
  Turn turn(judged(kMoved));
  turn.run("嗯嗯嗯", "hi");
  CHECK(turn.models_asked().empty());
  CHECK(turn.event() == R"(message|-|{"eval_skip_reason": "short_user_msg"}|0|0)");
  CHECK(turn.generations().empty());
  // The memories do not depend on it.
  CHECK(turn.count("companion_memories") == "2");
}

TEST_CASE("post_process::the_evaluation_needs_an_affinity_row", "[db]") {
  Turn turn(judged(kMoved));
  turn.sql("DELETE FROM engine.companion_affinity");
  turn.run("hello there", "hi");
  CHECK(turn.models_asked().empty());
  CHECK(turn.event() == R"(message|-|{"eval_skip_reason": "no_persona_or_affinity"}|0|0)");
}

TEST_CASE("post_process::summary_only_when_moved_and_configured", "[db]") {
  const auto clause = [](Turn& turn) {
    return turn.text("SELECT COALESCE(feeling_clause, '-') FROM engine.companion_affinity");
  };
  SECTION("moved and configured") {
    Turn turn(judged(kMoved), kModelsWithSummary);
    turn.run("hello there", "hi");
    CHECK(turn.models_asked() == "fake/judge fake/summary ");
    CHECK(clause(turn) == "she warms to him");
    CHECK(turn.generations() ==
          "affinity_evaluation:gen-judge:fake/judge,affinity_summary:gen-summary:fake/summary");
    // The judge's fresh reason is among those the summary reads. The embeddings are asked for
    // beside it and may come after.
    for (const Value& request : turn.provider().requests()) {
      if (request["body"]["model"] == "fake/summary") {
        CHECK(request["body"]["messages"][1]["content"].get<std::string>().contains("kind words"));
      }
    }
  }
  SECTION("nothing moved") {
    Turn turn(judged(kNeutral), kModelsWithSummary);
    turn.run("hello there", "hi");
    CHECK(turn.models_asked() == "fake/judge ");
    CHECK(clause(turn) == "-");
  }
  SECTION("no axis in scope") {
    Turn turn(judged(kMoved), kModelsWithSummary);
    auto in = turn.inputs("hello there", "hi");
    std::get<core::Event::UserMessage>(in.event.value).affinity_scope = core::AffinityScope::none();
    turn.run(std::move(in));
    CHECK(turn.models_asked() == "fake/judge ");
  }
  SECTION("an answer that does not read") {
    Turn turn(script({
                  answering("fake/judge", kMoved, "gen-judge"),
                  answering("fake/summary", "she warms to him", "gen-summary"),
              }),
              kModelsWithSummary, "UPDATE engine.companion_affinity SET feeling_clause = 'old';");
    turn.run("hello there", "hi");
    CHECK(clause(turn) == "old");
    CHECK(turn.generations().contains("gen-summary"));
    CHECK(turn.log().contains("affinity summary output unparseable; keeping old clause"));
  }
}

// An answer that does not read is not asked for again: its generation is recorded, and the event
// carries it with no grade, no reason and no skip reason.
TEST_CASE("post_process::a_malformed_verdict_moves_nothing_and_is_recorded", "[db]") {
  for (const char* raw : {"I would rather not say.", R"({"trust":{"grade":9},"reason":"x"})"}) {
    Turn turn(judged(raw), kModelsWithSummary);
    turn.run("hello there", "hi");
    CHECK(turn.models_asked() == "fake/judge ");
    CHECK(turn.event() == "message|gen-judge|{}|0|0");
    CHECK(turn.generations() == "affinity_evaluation:gen-judge:fake/judge");
    CHECK(turn.text("SELECT trust::text FROM engine.companion_affinity") == "0");
  }
}

TEST_CASE("post_process::an_answer_without_a_generation_id_still_counts", "[db]") {
  Turn turn(script({answering("fake/judge", kMoved, "")}));
  turn.run("hello there", "hi");
  CHECK(
      turn.event() ==
      R"(message|-|{"affinity_reason": "kind words", "eval_skip_reason": "eval_no_generation_id"}|0|0)");
  CHECK(turn.generations().empty());
  CHECK(turn.text("SELECT (trust > 0)::text FROM engine.companion_affinity") == "true");
}

TEST_CASE("post_process::a_failed_evaluation_leaves_its_failures", "[db]") {
  SECTION("the whole chain") {
    Turn turn(script({down("fake/judge")}));
    turn.run("hello there", "hi");
    CHECK(turn.event() == "message|-|{}|1|0");
    CHECK(turn.text("SELECT concat_ws('|', a->>'task', a->>'model', a->>'http_status') FROM "
                    "engine.companion_affinity_events, jsonb_array_elements(llm_attempts) a") ==
          "affinity_evaluation|fake/judge|503");
    CHECK(turn.generations().empty());
    CHECK(turn.log().contains("affinity eval LLM call failed: "));
    CHECK(turn.count("companion_memories") == "2");
  }
  SECTION("a hop the next model made good") {
    Turn turn(script({down("fake/judge"), answering("fake/second", kMoved, "gen-second")}),
              kModelsWithFallback);
    turn.run("hello there", "hi");
    CHECK(turn.event() == R"(message|gen-second|{"affinity_reason": "kind words"}|1|0)");
    CHECK(turn.generations() == "affinity_evaluation:gen-second:fake/second");
  }
  SECTION("out of time") {
    Value late = Value::object();
    late["chunks"] = Value::parse(R"([{"data":"{}","delay_ms":4000}])");
    Turn turn(script({rule("fake/judge", std::move(late))}));
    const auto eval = turn.evaluate(std::chrono::seconds(1));
    CHECK(eval.verdict == AffinityVerdict{});
    CHECK(eval.generation_id == std::nullopt);
    CHECK(eval.skip_reason == std::nullopt);
    REQUIRE(eval.failures.size() == 1);
    CHECK(Value(core::Json(eval.failures.front())) ==
          Value::parse(R"({"task":"affinity_evaluation","model":"fake/judge",
            "kind":"total_timeout","message":"affinity eval timeout after 1s"})"));
    CHECK(turn.log().contains("affinity eval timed out after 1s; using rule-only deltas"));
  }
}

TEST_CASE("post_process::a_dead_session_gets_nothing", "[db]") {
  const std::string archive = "UPDATE engine.chat_sessions SET archived = true;";
  const std::string erase = std::format(
      "INSERT INTO engine.user_erasures (user_id, erased_at) VALUES ('{}', now());", kUser);
  const auto nothing_written = [](Turn& turn) {
    CHECK(turn.count("relationship_journal") == "0");
    CHECK(turn.count("companion_memories") == "0");
    CHECK(turn.count("companion_affinity_events") == "0");
  };
  for (const std::string& gone : {archive, erase}) {
    Turn turn(judged(kMoved), kModels, gone);
    turn.run("hello there", "hi");
    nothing_written(turn);
    CHECK(turn.count("relationship_scan_state") == "0");
    CHECK(turn.provider().requests().empty());
  }
  // The session goes while the calls are out: their answers are dropped without a word.
  Value slow = Value::object();
  slow["chunks"] = Value::array();
  slow["chunks"].push_back(Value::object());
  slow["chunks"][0]["delay_ms"] = 1500;
  slow["chunks"][0]["data"] = answer("fake/judge", kMoved, "gen-judge").dump();
  Value embedding = Value::parse(R"({"match":{"path":"/v1/embeddings"},"times":100,
    "respond":{"chunks":[{"delay_ms":1500,"data":""}]}})");
  std::string vector = "0.1";
  for (int i = 1; i < 512; ++i) {
    vector += ",0.1";
  }
  embedding["respond"]["chunks"][0]["data"] =
      std::format(R"({{"data":[{{"index":0,"embedding":[{}]}}]}})", vector);
  for (const std::string& gone : {archive, erase}) {
    Turn turn(script({rule("fake/judge", slow), embedding}));
    asio::co_spawn(
        turn.io(),
        [](eros::store::Pool pool, std::string sql) -> asio::awaitable<void> {
          // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads
          // as uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
          const auto executor = co_await asio::this_coro::executor;
          asio::steady_timer timer(executor, std::chrono::milliseconds(600));
          co_await timer.async_wait(asio::use_awaitable);
          co_await run_script(std::move(pool), std::move(sql));
        }(turn.pool(), gone),
        asio::detached);
    turn.run("hello there", "hi");
    CHECK(turn.count("relationship_scan_state") == "1");
    CHECK(turn.count("companion_memories") == "0");
    CHECK(turn.count("companion_affinity_events") == "0");
    CHECK(turn.models_asked() == "fake/judge ");
  }
}

TEST_CASE("post_process::a_failed_embedding_costs_the_memories_alone", "[db]") {
  Turn turn(script({
      answering("fake/judge", kMoved, "gen-judge"),
      Value::parse(R"({"match":{"path":"/v1/embeddings"},"times":100,"respond":
                      {"openrouter_error":{"status":500,"code":500,"message":"down"}}})"),
  }));
  turn.run("hello there", "hi");
  CHECK(turn.count("companion_memories") == "0");
  CHECK(turn.event().starts_with("message|gen-judge|"));
  CHECK(turn.log().contains(
      "WARN eros_engine_cpp: relationship memory upsert failed: embed failed: "));
  CHECK(turn.log().contains("WARN eros_engine_cpp: profile memory upsert failed: embed failed: "));
}

TEST_CASE("post_process::what_is_remembered", "[db]") {
  SECTION("a blank message on the relationship layer alone") {
    Turn turn(judged(kMoved));
    turn.run("  ", "hi");
    CHECK(turn.text("SELECT string_agg(content, ';') FROM engine.companion_memories") ==
          "用户：  ");
  }
  SECTION("nothing of a turn she did not answer in words") {
    Turn turn(judged(kMoved));
    turn.run("hello there", "");
    CHECK(turn.count("companion_memories") == "0");
    CHECK(turn.event() == R"(message|-|{"eval_skip_reason": "empty_assistant"}|0|0)");
    CHECK(turn.count("relationship_scan_state") == "1");
  }
  SECTION("one row a layer for a burst, which the judge reads whole") {
    Turn turn(judged(kMoved));
    auto in = turn.inputs("hello there", "one");
    in.produced.push_back(
        {.message_id = id("00000000-0000-0000-0000-0000000000e3"), .full_text = "two"});
    turn.run(std::move(in));
    CHECK(turn.count("companion_memories") == "2");
    CHECK(turn.count("companion_affinity_events") == "1");
    const auto requests = turn.provider().requests();
    CHECK(std::ranges::any_of(requests, [](const Value& request) {
      return request["path"] == "/api/v1/chat/completions" &&
             request["body"]["messages"][1]["content"].get<std::string>().contains("one\ntwo");
    }));
  }
}

TEST_CASE("post_process::a_ghosted_turn_is_counted", "[db]") {
  Turn turn(judged(kMoved));
  auto in = turn.inputs("hello there", "");
  in.plan = plan_of(ActionType::Ghost);
  turn.run(std::move(in));
  CHECK(turn.text("SELECT concat_ws('|', ghost_streak, total_ghosts) FROM "
                  "engine.companion_affinity") == "1|1");
  CHECK(turn.event() == "ghost|-|{}|0|0");
  CHECK(turn.models_asked().empty());
}

TEST_CASE("post_process::a_refused_action_drops_a_tier_and_ends_her_event", "[db]") {
  Turn turn(judged(kNeutral), kModels,
            "UPDATE engine.companion_affinity SET trust = 0.5, intrigue = 0.5, intimacy = 0.5, "
            "tension = 0.5; INSERT INTO engine.persona_events (instance_id, event_key, kind, "
            "started_at, ends_at) VALUES ('00000000-0000-0000-0000-0000000000b1', 'k', "
            "'having_sex_together', '2026-12-01T23:20:00Z', now() + interval '1 hour');");
  auto in = turn.inputs("", "no");
  in.event = user_event("", UserAction{UserAction::Kiss{}});
  in.plan.action_response = ActionResponse::Refuse;
  turn.run(std::move(in));
  // An action turn is judged however short its text.
  CHECK(turn.models_asked() == "fake/judge ");
  CHECK(turn.text("SELECT concat_ws('|', trust >= 0.35, intimacy < 0.35, tension < 0.35) FROM "
                  "engine.companion_affinity") == "t|t|t");
  CHECK(turn.text("SELECT (ends_at <= now())::text FROM engine.persona_events") == "true");
}

// A date's turn is scored by its settlement: its event goes to the parent session, and the date
// leaves no memory and no count.
TEST_CASE("post_process::a_date_turn_is_not_judged", "[db]") {
  constexpr std::string_view kDate = "00000000-0000-0000-0000-0000000000d5";
  Turn turn(judged(kMoved), kModels,
            std::format(
                "INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES "
                "('{0}', '{1}', '{2}', 'activity'); INSERT INTO engine.activities (session_id, "
                "sub_session_id, duration, place, content) VALUES ('{3}', '{0}', 'short', 'park', "
                "'walk'); UPDATE engine.chat_messages SET session_id = '{0}';",
                kDate, kUser, kInstance, kSession));
  auto in = turn.inputs("hello there", "hi");
  in.session_id = id(kDate);
  in.plan.affinity_deltas.trust = 0.5;
  turn.run(std::move(in));
  CHECK(turn.event() == R"(message|-|{"eval_skip_reason": "activity"}|0|0)");
  CHECK(turn.text("SELECT concat_ws('|', session_id, trust) FROM engine.companion_affinity") ==
        std::format("{}|0", kSession));
  CHECK(turn.count("companion_memories") == "0");
  CHECK(turn.count("relationship_scan_state") == "0");
  CHECK(turn.models_asked().empty());
}

// The secretary of a chat turn reads its scene and writes down where she is; without one, as on a
// date, she is not asked.
TEST_CASE("post_process::the_scene_secretary_runs_on_a_chat_turn", "[db]") {
  Turn turn(script({
                answering("fake/judge", kNeutral, "gen-judge"),
                answering("fake/secretary", "在山顶看风景", "gen-scene"),
            }),
            R"(
[tasks.affinity_evaluation]
model = "fake/judge"
[tasks.scene_extraction]
model = "fake/secretary"
filter_prompt = "p"
)");
  auto in = turn.inputs("hello there", "hi");
  turn.run(std::move(in));
  CHECK(turn.models_asked() == "fake/judge ");
  auto chat = turn.inputs("hello there", "hi");
  chat.secretary =
      pipeline::SecretaryTurn{.scene = "和对方在爬山", .user_image = {}, .stored_place = {}};
  turn.run(std::move(chat));
  CHECK(turn.text("SELECT concat_ws('|', role, status, scene, generation_id, "
                  "payload->>'scene') FROM engine.chat_scene_events") ==
        "secretary|ok|在山顶看风景|gen-scene|和对方在爬山");
  CHECK(turn.text("SELECT place FROM engine.chat_scene_state") == "在山顶看风景");
}

TEST_CASE("post_process::reaction_due_is_a_strict_draw") {
  CHECK_FALSE(pipeline::reaction_due(0.0, 0.0));
  CHECK(pipeline::reaction_due(1.0, 0.999));
  CHECK_FALSE(pipeline::reaction_due(0.25, 0.25));
  CHECK(pipeline::reaction_due(0.25, 0.249));
}

TEST_CASE("post_process::her_reaction_to_the_message", "[db]") {
  const auto models = [](std::string_view probability) {
    return std::format("[tasks.affinity_evaluation]\nmodel = \"fake/judge\"\n"
                       "[tasks.chat_reaction]\nmodel = \"fake/reactor\"\nprobability = {}\n"
                       "filter_prompt = \"pick one\"\n",
                       probability);
  };
  const Value judge = answering("fake/judge", kNeutral, "gen-judge");
  const Value rules =
      script({judge, answering("fake/reactor", R"({"emoji":"🎉"})", "gen-reaction")});
  const auto reaction = [](Turn& turn) {
    return turn.text("SELECT COALESCE(reaction, '-') FROM engine.chat_messages WHERE id = '" +
                     std::string(kMessage) + "'");
  };
  // The bodies of the reaction calls.
  const auto asked = [](const Turn& turn) {
    std::vector<Value> out;
    for (const Value& request : turn.provider().requests()) {
      if (request["body"].value("model", "") == "fake/reactor") {
        out.push_back(request["body"]);
      }
    }
    return out;
  };
  const auto payload = [&](const Turn& turn) {
    return asked(turn).at(0)["messages"][1]["content"].get<std::string>();
  };
  SECTION("a turn she answered") {
    Turn turn(rules, models("1.0"));
    auto in = turn.inputs("hello there", "one");
    in.produced.push_back(
        {.message_id = id("00000000-0000-0000-0000-0000000000e3"), .full_text = " \n"});
    in.produced.push_back(
        {.message_id = id("00000000-0000-0000-0000-0000000000e4"), .full_text = "two"});
    in.reaction = pipeline::ReactionTurn{};
    std::get<core::Event::UserMessage>(in.event.value).audit =
        core::LlmAudit{.user = "client-1", .session_id = std::nullopt, .metadata = std::nullopt};
    turn.run(std::move(in));
    REQUIRE(asked(turn).size() == 1);
    CHECK(reaction(turn) == "🎉");
    CHECK(turn.generations().contains("chat_reaction:gen-reaction:fake/reactor"));
    CHECK(payload(turn).ends_with("[对方这条消息]\nhello there\n\n[她的回复]\none\ntwo"));
    CHECK(asked(turn).at(0)["user"] == "client-1");
    // The rest of the turn is done beside it.
    CHECK(turn.count("companion_memories") == "2");
    CHECK(turn.count("companion_affinity_events") == "1");
  }
  SECTION("a picture answered with a picture") {
    Turn turn(rules, models("1.0"));
    auto in = turn.inputs("", "");
    in.plan.image_caption = "a cat";
    in.reaction = pipeline::ReactionTurn{.user_image = pipeline::turn::UserImage{}};
    const pipeline::turn::UserImage image;
    const std::string line = pipeline::turn::with_image(&image, "");
    turn.run(std::move(in));
    CHECK(reaction(turn) == "🎉");
    CHECK(payload(turn).ends_with("[对方这条消息]\n" + line + "\n\n[她的回复]\na cat"));
  }
  SECTION("an action without words") {
    Turn turn(rules, models("1.0"));
    auto in = turn.inputs("", "hi");
    in.event = user_event("", UserAction{UserAction::Kiss{}});
    in.reaction = pipeline::ReactionTurn{};
    turn.run(std::move(in));
    CHECK(reaction(turn) == "🎉");
    const UserAction kiss{UserAction::Kiss{}};
    const std::string line = eros::server::prompt::user_text_with_action(&kiss, std::nullopt, "");
    CHECK(payload(turn).ends_with("[对方这条消息]\n" + line + "\n\n[她的回复]\nhi"));
  }
  SECTION("a call that fails costs the turn nothing") {
    Turn turn(script({judge, down("fake/reactor")}), models("1.0"));
    auto in = turn.inputs("hello there", "hi");
    in.reaction = pipeline::ReactionTurn{};
    turn.run(std::move(in));
    CHECK(asked(turn).size() == 1);
    CHECK(reaction(turn) == "-");
    CHECK(turn.count("companion_memories") == "2");
    CHECK(turn.count("companion_affinity_events") == "1");
  }
  const auto never = [&](std::string_view probability, const auto& change) {
    Turn turn(rules, models(probability));
    auto in = turn.inputs("hello there", "hi");
    in.reaction = pipeline::ReactionTurn{};
    change(in);
    turn.run(std::move(in));
    CHECK(asked(turn).empty());
    CHECK(reaction(turn) == "-");
  };
  SECTION("a chance of nought") {
    never("0.0", [](pipeline::PostProcessInputs&) {});
  }
  SECTION("no chat turn") {
    never("1.0", [](pipeline::PostProcessInputs& in) { in.reaction.reset(); });
  }
  SECTION("a blank reply") {
    never("1.0", [](pipeline::PostProcessInputs& in) { in.produced.front().full_text = "  "; });
  }
  SECTION("a blank message") {
    never("1.0", [](pipeline::PostProcessInputs& in) { in.event = user_event(" \n"); });
  }
  SECTION("nothing the user sent") {
    never("1.0",
          [](pipeline::PostProcessInputs& in) { in.event = core::Event{core::Event::AppOpen{}}; });
  }
}

// Each chain reads every message of the turn that says something, with the action's marker in front
// of the user's line. The judge does not depend on them.
TEST_CASE("post_process::the_insight_chains_run_beside_the_judge", "[db]") {
  Turn turn(script({
                answering("fake/judge", kNeutral, "gen-judge"),
                answering("fake/facts", R"({"facts":[{"content":"likes hiking"}]})", "gen-facts"),
                answering("fake/hers", R"({"facts":["lives in Oslo"]})", "gen-hers"),
                answering("fake/fields", R"({"location":"Oslo"})", "gen-fields"),
                down("fake/his"),
            }),
            R"(
[tasks.affinity_evaluation]
model = "fake/judge"
[tasks.insight_extraction]
model = "fake/facts"
filter_prompt = "p"
[tasks.character_insight_extraction]
model = "fake/hers"
filter_prompt = "p"
[tasks.character_insight_structuring]
model = "fake/fields"
[tasks.user_insight_extraction]
model = "fake/his"
filter_prompt = "p"
)",
            std::format("INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES "
                        "('00000000-0000-0000-0000-0000000000e2', '{0}', 'assistant', 'one'), "
                        "('00000000-0000-0000-0000-0000000000e3', '{0}', 'assistant', ''), "
                        "('00000000-0000-0000-0000-0000000000e4', '{0}', 'assistant', 'two');",
                        kSession));
  auto in = turn.inputs("", "one");
  in.event = user_event("", UserAction{UserAction::Kiss{}});
  in.produced.push_back(
      {.message_id = id("00000000-0000-0000-0000-0000000000e3"), .full_text = ""});
  in.produced.push_back(
      {.message_id = id("00000000-0000-0000-0000-0000000000e4"), .full_text = "two"});
  turn.run(std::move(in));

  CHECK(turn.event().starts_with("message|gen-judge|"));
  CHECK(turn.text("SELECT string_agg(right(message_id::text, 2), ',' ORDER BY created_at) FROM "
                  "engine.human_insights_events") == "e2,e4");
  CHECK(turn.text("SELECT concat_ws('|', content, occurrences) FROM engine.human_facts") ==
        "likes hiking|2");
  CHECK(turn.count("character_insights_events") == "4");
  CHECK(turn.text("SELECT location FROM engine.character_insights") == "Oslo");
  CHECK(turn.count("user_insights_events") == "0");
  std::vector<std::string> read;
  for (const Value& request : turn.provider().requests()) {
    if (request["body"].value("model", "") == "fake/facts") {
      read.push_back(request["body"]["messages"][1]["content"].get<std::string>());
    }
  }
  const UserAction kiss{UserAction::Kiss{}};
  const std::string line = eros::server::prompt::user_text_with_action(&kiss, std::nullopt, "");
  CHECK_FALSE(line.empty());
  CHECK(read == std::vector<std::string>{
                    eros::server::prompt::facts_user_message(line, "one"),
                    eros::server::prompt::facts_user_message(line, "two"),
                });
}

// The scan reads up to the turn's own reply: the row of a later turn waits. It is dated in the
// time zone the turn was sent from.
TEST_CASE("post_process::the_twentieth_turn_scans_the_relationship", "[db]") {
  const std::string seed = std::format(
      "INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES "
      "('00000000-0000-0000-0000-0000000000e2', '{0}', 'assistant', 'hi, you', "
      "'2026-12-01T23:30:05Z'), ('00000000-0000-0000-0000-0000000000e3', '{0}', 'user', 'later', "
      "'2026-12-01T23:31:00Z'); INSERT INTO engine.relationship_scan_state (instance_id, "
      "scanned_through_at, live_from_at, pending_turns) VALUES ('{1}', '2026-12-01T00:00:00Z', "
      "'2026-12-01T00:00:00Z', {2});",
      kSession, kInstance, eros::store::repo::scan_state::SCAN_K - 1);
  Value rules = judged(kNeutral);
  rules["rules"].push_back(answering("fake/scan", R"({"episode":"聊了一会儿。"})", "gen-scan"));
  Turn turn(rules,
            std::string(kModels) +
                "[tasks.dreaming_scan]\nmodel = \"fake/scan\"\nfilter_prompt = \"p\"\n",
            seed);
  auto in = turn.inputs("hello there", "hi, you");
  in.user_locale = eros::server::holiday::UserLocale::resolve("Asia/Taipei", {}, {});
  turn.run(std::move(in));
  std::string asked;
  for (const Value& request : turn.provider().requests()) {
    if (request["body"].value("model", "") == "fake/scan") {
      asked = request["body"]["messages"].back()["content"].get<std::string>();
    }
  }
  CAPTURE(asked);
  CHECK(asked.contains(" 2026-12-02 07:30] "));
  CHECK_FALSE(asked.contains("2026-12-01"));
  CHECK(turn.text("SELECT user_timezone FROM engine.relationship_scan_state") == "Asia/Taipei");
  CHECK(turn.text("SELECT concat_ws('|', pending_turns, scanned_through_at = "
                  "'2026-12-01T23:30:05Z', claimed_at IS NULL, episodes_since_arc) FROM "
                  "engine.relationship_scan_state") == "19|t|t|1");
  CHECK(turn.text("SELECT concat_ws('|', summary, ended_at = '2026-12-01T23:30:05Z') FROM "
                  "engine.relationship_episodes") == "聊了一会儿。|t");
}
