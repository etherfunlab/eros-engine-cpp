// SPDX-License-Identifier: MIT
// The streamed judge call: its reasoning, its chain of models, what each attempt leaves, and its
// limits, over a migrated database and the fake provider.
#include "app_state.hpp"
#include "log.hpp"
#include "pipeline/reasoning_call.hpp"
#include "support/app_test.hpp"
#include "support/fake_provider.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"
#include "timeout.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include <chrono>
#include <optional>
#include <sstream>
#include <stdexcept>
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
using eros::llm::failure::GatewayKind;
using eros::llm::testing::FakeProvider;
using eros::server::AppState;
using eros::server::testing::provider_state;
using eros::server::testing::run_until_done;
using eros::store::testing::id;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;
using pipeline::PdeStatus;
using Texts = std::vector<std::string>;

constexpr std::string_view kSession = "00000000-0000-0000-0000-0000000000d1";

// One `data:` event of an answer: a delta, and the fields beside it. GCC wants a default for every
// member a designated initialiser leaves out.
struct Piece {
  // NOLINTBEGIN(readability-redundant-member-init)
  std::string reasoning = {};
  std::string content = {};
  std::string id = {};
  std::string finish_reason = {};
  // NOLINTEND(readability-redundant-member-init)
  int delay_ms = 0;
};

Value chunk_of(const Piece& piece) {
  Value frame = Value::object();
  Value choice = Value::parse(R"({"delta":{}})");
  if (!piece.reasoning.empty()) {
    choice["delta"]["reasoning"] = piece.reasoning;
  }
  if (!piece.content.empty()) {
    choice["delta"]["content"] = piece.content;
  }
  if (!piece.finish_reason.empty()) {
    choice["finish_reason"] = piece.finish_reason;
  }
  if (!piece.id.empty()) {
    frame["id"] = piece.id;
    frame["model"] = "served/" + piece.id;
  }
  frame["choices"] = Value::array({std::move(choice)});
  Value chunk = Value::object();
  chunk["data"] = "data: " + frame.dump() + "\n\n";
  chunk["delay_ms"] = piece.delay_ms;
  return chunk;
}

// The rule that answers `model` with `respond`, every time.
Value rule(std::string_view model, Value respond) {
  Value out = Value::parse(R"({"match":{},"times":100})");
  out["match"]["model"] = model;
  out["respond"] = std::move(respond);
  return out;
}

Value answering(std::string_view model, const std::vector<Piece>& pieces) {
  Value respond = Value::parse(R"({"chunks":[]})");
  for (const Piece& piece : pieces) {
    respond["chunks"].push_back(chunk_of(piece));
  }
  respond["chunks"].push_back(Value::parse(R"({"data":"data: [DONE]\n\n"})"));
  return rule(model, std::move(respond));
}

Value down(std::string_view model) {
  return rule(
      model, Value::parse(R"({"openrouter_error":{"status":500,"code":500,"message":"no luck"}})"));
}

Value script(const std::vector<Value>& rules) {
  Value out = Value::parse(R"({"rules":[]})");
  for (const Value& one : rules) {
    out["rules"].push_back(one);
  }
  return out;
}

std::optional<int> number(std::string_view text) {
  if (text.empty() || text.find_first_not_of("0123456789") != std::string_view::npos) {
    return std::nullopt;
  }
  return std::stoi(std::string(text));
}

std::optional<std::string> reply_field(std::string_view text) {
  const Value read = Value::parse(text, nullptr, false);
  if (!read.is_object() || !read.contains("reply")) {
    return std::nullopt;
  }
  return read["reply"].get<std::string>();
}

pipeline::JudgeCall call(const Texts& chain,
                         std::chrono::milliseconds budget = std::chrono::seconds(10)) {
  return {
      .task = "pde_decision",
      .session_id = id(kSession),
      .chain = chain,
      .system = "sys",
      .user = "ctx",
      .temperature = 0.5F,
      .max_tokens = 400,
      .sampling = eros::llm::model_config::Sampling(),
      .response_format = Value::parse(R"({"type":"json_object"})"),
      .open_cap = budget,
      .attempt_budget = budget,
  };
}

template <class T> asio::awaitable<T> on_strand(asio::awaitable<T> task) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  co_return co_await asio::co_spawn(asio::make_strand(executor), std::move(task),
                                    asio::use_awaitable);
}

class Judge {
public:
  explicit Judge(const std::vector<Value>& rules)
      : provider_(script(rules)), pool_(run_until_done(io_, seeded_pool(database_.url(), ""))),
        state_(provider_state(pool_, provider_)) {
    eros::server::log::init([](std::string_view) { return std::optional<std::string>{}; }, logged_,
                            errors_);
  }

  template <class V = int>
  pipeline::JudgeRun<V> run(pipeline::JudgeCall judge_call,
                            std::optional<V> (*parse)(std::string_view) = number) {
    return run_until_done(io_, on_strand(started(std::move(judge_call), parse)));
  }

  // The call with `sink` for its reasoning.
  pipeline::JudgeRun<int> run_into(pipeline::ReasoningSink sink, pipeline::JudgeCall judge_call) {
    return run_until_done(io_, on_strand(pipeline::reasoning_call<int>(
                                   state_, std::move(judge_call), number, std::move(sink))));
  }

  // Whether the call, cancelled after `limit`, has ended without a run.
  bool cancelled_after(std::chrono::milliseconds limit, pipeline::JudgeCall judge_call) {
    return !run_until_done(
        io_, on_strand(eros::server::timeout(limit, started(std::move(judge_call), number))));
  }

  // The generations stored, by their id: task, session, model and served model.
  std::string generations() {
    return run_until_done(
        io_,
        scalar<std::string>(pool_, "SELECT COALESCE(string_agg(concat_ws('|', generation_id, task, "
                                   "session_id, model), ',' ORDER BY generation_id), '') FROM "
                                   "engine.llm_generations"));
  }

  [[nodiscard]] const Texts& reasoning() const { return reasoning_; }
  [[nodiscard]] std::vector<Value> requests() const { return provider_.requests(); }
  [[nodiscard]] bool logged(std::string_view line) const {
    return (logged_.str() + errors_.str()).contains(line);
  }

private:
  template <class V>
  asio::awaitable<pipeline::JudgeRun<V>> started(pipeline::JudgeCall judge_call,
                                                 std::optional<V> (*parse)(std::string_view)) {
    return pipeline::reasoning_call<V>(
        state_, std::move(judge_call), parse,
        [this](std::string piece) { reasoning_.push_back(std::move(piece)); });
  }

  TestDatabase database_;
  FakeProvider provider_;
  asio::io_context io_;
  eros::store::Pool pool_;
  AppState state_;
  std::ostringstream logged_;
  std::ostringstream errors_;
  Texts reasoning_;
};

// `answering` whose response begins `delay_ms` late and, once written, stays open.
Value late_and_stalled(std::string_view model, int delay_ms, const std::vector<Piece>& pieces) {
  Value out = rule(model, Value::parse(R"({"chunks":[],"end":"stall"})"));
  out["respond"]["delay_ms"] = delay_ms;
  for (const Piece& piece : pieces) {
    out["respond"]["chunks"].push_back(chunk_of(piece));
  }
  return out;
}

const eros::llm::failure::GatewayError& gateway(const pipeline::JudgeOutcome& run) {
  REQUIRE(run.failures.size() == 1);
  return std::get<eros::llm::failure::GatewayError>(run.failures.front().value);
}

// A verdict in the letters a byte-level vocabulary spells its bytes with.
constexpr std::string_view kGarbled = R"({ĊĠĠĠ"reply":Ġ"HelloĠthere."Ċ})";

} // namespace

TEST_CASE("reasoning_call::reasoning_streams_then_the_verdict_parses", "[db]") {
  Judge judge({
      answering("a",
                {{.reasoning = "先想"}, {.reasoning = "再定"}, {.content = "42", .id = "gen-a"}}),
  });
  const auto run = judge.run(call({"a"}));
  CHECK(judge.reasoning() == Texts{"先想", "再定"});
  CHECK(run.status == PdeStatus::Ok);
  CHECK(run.verdict == 42);
  CHECK(run.reasoning == "先想再定");
  CHECK(run.raw == std::nullopt);
  CHECK(run.generation_id == "gen-a");
  CHECK(run.failures.empty());
  CHECK(judge.generations() ==
        "gen-a|pde_decision|00000000-0000-0000-0000-0000000000d1|served/gen-a");

  const auto requests = judge.requests();
  REQUIRE(requests.size() == 1);
  const Value& body = requests.front()["body"];
  CHECK(body["model"] == "a");
  CHECK(body["stream"] == true);
  CHECK(body["temperature"] == 0.5);
  CHECK(body["max_tokens"] == 400);
  CHECK(body["response_format"] == Value::parse(R"({"type":"json_object"})"));
  CHECK(body["messages"] ==
        Value::parse(R"([{"role":"system","content":"sys"},{"role":"user","content":"ctx"}])"));
}

TEST_CASE("reasoning_call::reasoning_from_every_attempt_is_kept", "[db]") {
  Judge judge({
      answering("a", {{.reasoning = "甲"}, {.content = "不是数字", .id = "gen-a"}}),
      answering("b", {{.reasoning = "乙"}, {.content = "7", .id = "gen-b"}}),
  });
  const auto run = judge.run(call({"a", "b"}));
  CHECK(judge.reasoning() == Texts{"甲", "乙"});
  CHECK(run.verdict == 7);
  CHECK(run.reasoning == "甲乙");
  // The verdict is the second model's: the first one's text and generation are not the run's.
  CHECK(run.raw == std::nullopt);
  CHECK(run.generation_id == "gen-b");
  CHECK(run.failures.empty());
  CHECK(judge.generations() ==
        "gen-a|pde_decision|00000000-0000-0000-0000-0000000000d1|served/gen-a,"
        "gen-b|pde_decision|00000000-0000-0000-0000-0000000000d1|served/gen-b");
  CHECK(judge.logged("judge call: unparseable verdict; next task=\"pde_decision\" model=a"));
}

TEST_CASE("reasoning_call::a_failed_primary_falls_back_and_unparseable_is_parse_error", "[db]") {
  Judge judge({down("a"), answering("b", {{.content = "nope", .id = "gen-b"}})});
  const auto run = judge.run(call({"a", "b"}));
  CHECK(run.status == PdeStatus::ParseError);
  CHECK(run.verdict == std::nullopt);
  CHECK(run.raw == "nope");
  CHECK(run.generation_id == "gen-b");
  CHECK(run.failures.size() == 1);
  // The attempt that failed is no generation.
  CHECK(judge.generations() ==
        "gen-b|pde_decision|00000000-0000-0000-0000-0000000000d1|served/gen-b");
}

// The last attempt names the run, whatever the ones before it left.
TEST_CASE("reasoning_call::the_last_attempt_names_the_run", "[db]") {
  const std::vector<Value> rules{
      answering("bad", {{.content = "nope", .id = "gen-bad"}}),
      answering("empty", {{.content = "  \n", .id = "gen-empty"}}),
      down("down"),
  };
  {
    Judge judge(rules);
    const auto run = judge.run(call({"bad", "down"}));
    CHECK(run.status == PdeStatus::UpstreamError);
    CHECK(run.raw == std::nullopt);
    CHECK(run.generation_id == std::nullopt);
  }
  {
    Judge judge(rules);
    const auto run = judge.run(call({"down", "bad", "empty"}));
    CHECK(run.status == PdeStatus::Empty);
    CHECK(run.raw == std::nullopt);
    CHECK(run.generation_id == std::nullopt);
    CHECK(run.failures.size() == 1);
    CHECK(judge.logged("judge call: empty reply; next task=\"pde_decision\" model=empty"));
  }
  {
    Judge judge(rules);
    CHECK(judge.run(call({})).status == PdeStatus::GatewayError);
  }
}

TEST_CASE("reasoning_call::a_garbled_verdict_is_repaired_before_parsing", "[db]") {
  Judge judge({answering("a", {{.content = std::string(kGarbled), .id = "gen-g"}})});
  const auto run = judge.run<std::string>(call({"a"}), reply_field);
  CHECK(run.status == PdeStatus::Ok);
  CHECK(run.verdict == "Hello there.");
}

TEST_CASE("reasoning_call::a_truncated_garble_is_not_salvaged", "[db]") {
  Judge judge({
      answering("a",
                {{.content = std::string(kGarbled), .id = "gen-a", .finish_reason = "length"}}),
      answering("b", {{.content = R"({"reply":"b"})", .id = "gen-b"}}),
  });
  const auto run = judge.run<std::string>(call({"a", "b"}), reply_field);
  CHECK(run.verdict == "b");
  CHECK(gateway(run).kind == GatewayKind::ChainExhausted);
  // It was served, so it is a generation all the same.
  CHECK(judge.generations().contains("gen-a|"));

  const auto alone = judge.run<std::string>(call({"a"}), reply_field);
  CHECK(alone.status == PdeStatus::GatewayError);
  CHECK(gateway(alone).kind == GatewayKind::ChainExhausted);
  CHECK(alone.verdict == std::nullopt);
}

TEST_CASE("reasoning_call::unparseable_content_keeps_its_cleaned_text_as_raw", "[db]") {
  Judge judge({answering("a", {{.content = "```text\n不是数字\n```", .id = "gen-a"}})});
  const auto run = judge.run(call({"a"}));
  CHECK(run.status == PdeStatus::ParseError);
  CHECK(run.raw == "不是数字");
}

TEST_CASE("reasoning_call::the_attempt_budget_bounds_a_stream_and_the_chain_moves_on", "[db]") {
  Judge judge({
      answering("slow", {{.reasoning = "想"}, {.content = "1", .delay_ms = 5000}}),
      answering("fast", {{.content = "2"}}),
  });
  const auto run = judge.run(call({"slow", "fast"}, std::chrono::milliseconds(1500)));
  CHECK(run.verdict == 2);
  CHECK(run.reasoning == "想");
  CHECK(gateway(run).kind == GatewayKind::TotalTimeout);
  CHECK(gateway(run).message == "pde_decision total timeout after 1s");
  CHECK(judge.logged("judge call: attempt failed; next task=\"pde_decision\" model=slow error="));
}

// An open timeout names the limit it ran into: here the cap.
TEST_CASE("reasoning_call::the_open_cap_bounds_the_opening_alone", "[db]") {
  Judge judge({answering("a", {{.content = "1"}})});
  pipeline::JudgeCall capped = call({"a"});
  capped.open_cap = std::chrono::nanoseconds(1);
  const auto run = judge.run(std::move(capped));
  CHECK(run.status == PdeStatus::GatewayError);
  CHECK(gateway(run).kind == GatewayKind::OpenTimeout);
  CHECK(gateway(run).message == "pde_decision open timeout after 0s");
}

TEST_CASE("reasoning_call::an_open_cap_above_the_budget_is_cut_to_it", "[db]") {
  Judge judge({late_and_stalled("a", 6000, {})});
  pipeline::JudgeCall capped = call({"a"}, std::chrono::seconds(1));
  capped.open_cap = std::chrono::seconds(60);
  const auto start = std::chrono::steady_clock::now();
  const auto run = judge.run(std::move(capped));
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(4));
  CHECK(gateway(run).kind == GatewayKind::OpenTimeout);
  CHECK(gateway(run).message == "pde_decision open timeout after 1s");
}

// The wait for the stream to open comes out of the budget: counted from the opening, this attempt
// would last five seconds.
TEST_CASE("reasoning_call::the_deadline_runs_from_the_start_of_the_attempt", "[db]") {
  Judge judge({late_and_stalled("a", 2000, {{.reasoning = "想"}})});
  const auto start = std::chrono::steady_clock::now();
  const auto run = judge.run(call({"a"}, std::chrono::seconds(3)));
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(4500));
  CHECK(run.reasoning == "想");
  CHECK(gateway(run).kind == GatewayKind::TotalTimeout);
  CHECK(gateway(run).message == "pde_decision total timeout after 3s");
}

TEST_CASE("reasoning_call::a_provider_failure_names_the_run_over_a_later_timeout", "[db]") {
  Judge judge({down("a"), late_and_stalled("b", 0, {})});
  const auto run = judge.run(call({"a", "b"}, std::chrono::milliseconds(1500)));
  CHECK(run.status == PdeStatus::UpstreamError);
  REQUIRE(run.failures.size() == 2);
  CHECK(std::holds_alternative<eros::llm::failure::UpstreamAttempt>(run.failures[0].value));
  CHECK(std::holds_alternative<eros::llm::failure::GatewayError>(run.failures[1].value));
}

TEST_CASE("reasoning_call::a_sink_that_throws_ends_the_call", "[db]") {
  Judge judge({
      answering("a", {{.reasoning = "想"}, {.content = "1", .id = "gen-a"}}),
      answering("b", {{.content = "2", .id = "gen-b"}}),
  });
  CHECK_THROWS_WITH(
      judge.run_into([](const std::string&) { throw std::runtime_error("the reader has gone"); },
                     call({"a", "b"})),
      "the reader has gone");
  CHECK(judge.requests().size() == 1);
  CHECK(judge.generations().empty());
}

TEST_CASE("reasoning_call::a_cancelled_call_stops_at_once", "[db]") {
  Judge judge({
      answering("slow", {{.reasoning = "想"}, {.content = "1", .delay_ms = 5000}}),
      answering("next", {{.content = "2"}}),
  });
  const auto start = std::chrono::steady_clock::now();
  CHECK(judge.cancelled_after(std::chrono::milliseconds(700), call({"slow", "next"})));
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(4));
  // The chain did not move on.
  CHECK(judge.requests().size() == 1);
  CHECK(judge.generations().empty());
}

TEST_CASE("reasoning_call::the_status_names") {
  CHECK(as_str(PdeStatus::Ok) == "ok");
  CHECK(as_str(PdeStatus::Empty) == "empty");
  CHECK(as_str(PdeStatus::ParseError) == "parse_error");
  CHECK(as_str(PdeStatus::UpstreamError) == "upstream_error");
  CHECK(as_str(PdeStatus::GatewayError) == "gateway_error");
}
