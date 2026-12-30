// SPDX-License-Identifier: MIT
// The relationship scan: what one scan writes and settles, a claim lost while a provider is
// answering, an erasure and an archive during a scan, two workers on one relationship, the arc
// rewrite, the inline scan and the sweeper.
#include "config/env.hpp"
#include "pipeline/dreaming.hpp"
#include "pipeline/dreaming/scan.hpp"
#include "support/fake_provider.hpp"
#include "support/pipeline_test.hpp"
#include "support/repo_test.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/erasure.hpp"
#include "eros/store/repo/scan_state.hpp"
#include "eros/store/repo/session_archive.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace dreaming = eros::server::pipeline::dreaming;
namespace scan_state = eros::store::repo::scan_state;
using dreaming::ScanOutcome;
using dreaming::SweepTally;
using eros::core::Uuid;
using eros::core::Value;
using eros::server::config::Env;
using eros::server::testing::Bench;
using eros::server::testing::refuses;
using eros::server::testing::says;
using eros::server::testing::says_late;
using eros::server::testing::script;
using eros::server::testing::trigger;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;

constexpr std::string_view kInstance = "00000000-0000-0000-0000-0000000000b1";
constexpr std::string_view kOther = "00000000-0000-0000-0000-0000000000b2";
constexpr std::string_view kOwner = "00000000-0000-0000-0000-0000000000c1";
constexpr std::string_view kText = "00000000-0000-0000-0000-0000000000d1";
constexpr std::string_view kVoice = "00000000-0000-0000-0000-0000000000d2";
constexpr std::string_view kScan = "fake/scan";
constexpr std::string_view kArc = "fake/arc";
constexpr std::string_view kEmbed = "fake/embed";
constexpr std::string_view kModels = R"(
[tasks.dreaming_scan]
model = "fake/scan"
filter_prompt = "scan-system-prompt"
[tasks.arc_rewrite]
model = "fake/arc"
)";
constexpr std::string_view kModelsFallback = R"(
[tasks.dreaming_scan]
model = "fake/scan"
fallback = ["fake/spare"]
filter_prompt = "scan-system-prompt"
)";
constexpr std::chrono::milliseconds kDelay{700};

// The bound the tests scan to: the fourth row's.
constexpr std::string_view kBound = "2026-10-01T16:30:00Z";

// A chat row; its id ends in `n`.
std::string message(int n, std::string_view session, std::string_view role,
                    std::string_view content, std::string_view sent_at,
                    std::string_view channel = "") {
  return std::format(
      "INSERT INTO engine.chat_messages (id, session_id, role, content, channel, sent_at) VALUES "
      "('00000000-0000-0000-0000-{:012}', '{}', '{}', '{}', NULLIF('{}', ''), '{}');",
      n, session, role, content, channel, sent_at);
}

Uuid message_id(int n) { return id(std::format("00000000-0000-0000-0000-{:012}", n)); }

// Five rows of one chat. In Asia/Taipei the first is still of 10-01 and the others of 10-02, while
// all are of 10-01 in UTC; the fifth is past the bound.
std::string chat() {
  return message(1, kText, "assistant", "最近怎么样？", "2026-10-01T15:30:00Z") +
         message(2, kText, "user", "其实我一直喜欢你", "2026-10-01T16:10:00Z") +
         message(3, kText, "assistant", "我也喜欢你", "2026-10-01T16:20:00Z") +
         message(4, kText, "user", "我下个月要搬去大阪了", kBound) +
         message(5, kText, "user", "晚安啦", "2026-10-01T17:00:00Z");
}

// The relationship's state, its cursor just before the first row, claimed just now.
std::string claimed(int pending = 3, std::string_view cursor = "2026-10-01T15:29:59Z",
                    std::string_view instance = kInstance) {
  return std::format(
      "INSERT INTO engine.relationship_scan_state (instance_id, scanned_through_at, live_from_at, "
      "pending_turns, last_turn_at, user_timezone, claimed_at) VALUES ('{0}', '{1}', '{1}', {2}, "
      "now(), 'Asia/Taipei', now());",
      instance, cursor, pending);
}

constexpr std::string_view kAnswer =
    R"({"memories":[{"content":" 用户下个月搬去大阪 ","category":"Event","persistence":"ongoing"},
{"content":"  ","category":"fact"}],
"episode":"用户向 AI 表白，AI 回应了心意；用户说下个月要搬去大阪。",
"journal":[{"kind":"confession","realm":"real","occurred_at":"2026-10-02",
"summary":"用户向 AI 表白","source":"#2"}]})";

ScanOutcome scan(Bench& bench, std::string_view bound = kBound) {
  return bench.run(dreaming::scan_instance(bench.state(), id(kInstance), at(bound)));
}

// Cursor, pending turns, failures, whether it is claimed, episodes since the arc, arc failures.
std::string state_of(Bench& bench, std::string_view instance = kInstance) {
  return bench.text(std::format(
      "SELECT COALESCE((SELECT concat_ws('|', to_char(scanned_through_at AT TIME ZONE 'UTC', "
      "'MM-DD HH24:MI:SS'), pending_turns, scan_failures, claimed_at IS NOT NULL, "
      "episodes_since_arc, arc_failures) FROM engine.relationship_scan_state WHERE instance_id = "
      "'{}'), 'none')",
      instance));
}

constexpr std::string_view kUnsettled = "10-01 15:29:59|3|1|f|0|0";

std::string events(Bench& bench) {
  return bench.text(
      "SELECT COALESCE(string_agg(concat_ws('|', kind, status, COALESCE(model, '-'), "
      "served_fallback, rows_covered, memories_written, episode_written, journal_written, "
      "COALESCE(generation_id, '-')), E'\\n' ORDER BY id), '') FROM "
      "engine.relationship_scan_events");
}

// How many memories, episodes and journal rows there are.
std::string written(Bench& bench) {
  return bench.text("SELECT concat_ws('|', (SELECT count(*) FROM engine.companion_memories), "
                    "(SELECT count(*) FROM engine.relationship_episodes), (SELECT count(*) FROM "
                    "engine.relationship_journal))");
}

std::string arc_of(Bench& bench) {
  return bench.text("SELECT COALESCE((SELECT concat_ws('|', opening, arc, COALESCE(previous_arc, "
                    "'-'), to_char(folded_through AT TIME ZONE 'UTC', 'MM-DD HH24:MI:SS'), "
                    "COALESCE(generation_id, '-')) FROM engine.relationship_arcs), 'none')");
}

// Three episodes that no arc has absorbed.
std::string episodes() {
  return std::format(
      "INSERT INTO engine.relationship_episodes (instance_id, summary, started_at, ended_at) "
      "VALUES ('{0}', '第一次聊天，聊了喜欢的电影。', '2026-09-01T02:00:00Z', "
      "'2026-09-01T03:00:00Z'), ('{0}', '用户说工作压力大，AI 安慰了他。', "
      "'2026-09-10T02:00:00Z', '2026-09-11T03:00:00Z'), ('{0}', '在角色扮演中两人去了海边。', "
      "'2026-09-20T02:00:00Z', '2026-09-20T03:00:00Z');",
      kInstance);
}

std::string arc_counters(int waiting, int failures) {
  return std::format("UPDATE engine.relationship_scan_state SET episodes_since_arc = {}, "
                     "arc_failures = {};",
                     waiting, failures);
}

std::string unfolded(Bench& bench) {
  return bench.text("SELECT count(*)::text FROM engine.relationship_episodes WHERE NOT folded");
}

// The rule for embedding calls: `respond`, `times` over.
Value embeds(std::string_view respond, int times = 9) {
  Value rule = Value::parse(R"({"match":{"path":"/v1/embeddings"}})");
  rule["times"] = times;
  rule["respond"] = Value::parse(respond);
  return rule;
}

// Unit vectors for `count` texts, in one line of JSON.
std::string vectors(std::size_t count) {
  std::vector<double> unit(512, 0.0);
  unit[0] = 1.0;
  Value body = Value::object();
  body["data"] = Value::array();
  for (std::size_t i = 0; i < count; ++i) {
    Value entry = Value::object();
    entry["index"] = i;
    entry["embedding"] = unit;
    body["data"].push_back(std::move(entry));
  }
  return body.dump();
}

// The texts of the last call to `model`, one a message.
std::vector<std::string> asked(const Bench& bench, std::string_view model) {
  std::vector<std::string> out;
  for (const Value& request : bench.provider().requests()) {
    if (request["body"].value("model", "") == model) {
      out.clear();
      for (const Value& one : request["body"]["messages"]) {
        out.push_back(one["content"].get<std::string>());
      }
    }
  }
  return out;
}

// Runs `job` once `model` has been asked, while its answer is out.
template <class T>
asio::awaitable<void> once_asked(const Bench* bench, std::string model, asio::awaitable<T> job) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await bench->when_asked(std::move(model));
  const auto done = co_await std::move(job);
  if (!done) {
    throw std::runtime_error("the job failed");
  }
}

} // namespace

TEST_CASE("dreaming::a_scan_writes_and_settles", "[db]") {
  Bench bench(script({says(kScan, kAnswer, "gen-scan")}), kModels, chat() + claimed());
  CHECK(scan(bench) == ScanOutcome::Ok);

  const auto requests = bench.provider().requests();
  REQUIRE(requests.size() == 2);
  CHECK(requests[0]["body"]["user"] == "11111111-1111-1111-1111-111111111111");
  CHECK(asked(bench, kScan) == std::vector<std::string>{
                                   "scan-system-prompt",
                                   "[#1 2026-10-01 23:30] AI：最近怎么样？\n"
                                   "[#2 2026-10-02 00:10] 用户：其实我一直喜欢你\n"
                                   "[#3 2026-10-02 00:20] AI：我也喜欢你\n"
                                   "[#4 2026-10-02 00:30] 用户：我下个月要搬去大阪了",
                               });
  // One call for the memory and the moment.
  CHECK(requests[1]["body"]["input"] == Value({"用户下个月搬去大阪", "用户向 AI 表白"}));

  CHECK(bench.text("SELECT string_agg(concat_ws('|', content, category, session_id, user_id, "
                   "COALESCE(instance_id::text, '-'), metadata), ';') FROM "
                   "engine.companion_memories") ==
        std::format("用户下个月搬去大阪|event|{}|{}|-|{{\"persistence\": \"ongoing\"}}", kText,
                    kOwner));
  CHECK(bench.text("SELECT string_agg(concat_ws('|', instance_id, summary, started_at = "
                   "'2026-10-01T15:30:00Z', ended_at = '2026-10-01T16:30:00Z', "
                   "right(first_message_id::text, 1), right(last_message_id::text, 1), folded, "
                   "generation_id), ';') FROM engine.relationship_episodes") ==
        std::format("{}|用户向 AI 表白，AI "
                    "回应了心意；用户说下个月要搬去大阪。|t|t|1|4|f|gen-scan",
                    kInstance));
  CHECK(bench.text("SELECT string_agg(concat_ws('|', kind, realm, occurred_on, source, summary, "
                   "right(message_id::text, 1), recurrence, embedding IS NOT NULL), ';') FROM "
                   "engine.relationship_journal") ==
        "confession|real|2026-10-02|llm|用户向 AI 表白|2|none|t");
  // Two of the three turns are covered.
  CHECK(state_of(bench) == "10-01 16:30:00|1|0|f|1|0");
  CHECK(events(bench) == "scan|ok|fake/scan|f|4|1|t|1|gen-scan");
  CHECK(bench.text("SELECT concat_ws('|', task, session_id) FROM engine.llm_generations") ==
        std::format("dreaming_scan|{}", kText));
}

TEST_CASE("dreaming::near_right_answers", "[db]") {
  struct Case {
    std::string answer;
    ScanOutcome outcome;
    std::string event;
    // Memories, episodes, journal rows.
    std::string counts;
  };
  const std::vector<Case> cases{
      {
          .answer = "```json\n{\"episode\":\"聊了搬家。\"}\n```",
          .outcome = ScanOutcome::Ok,
          .event = "ok|0|t|0",
          .counts = "0|1|0",
      },
      {
          .answer = R"(整理如下 {"episode":{"summary":"聊了搬家。"},"memories":null} 完毕)",
          .outcome = ScanOutcome::Ok,
          .event = "ok|0|t|0",
          .counts = "0|1|0",
      },
      // The blocks of a wrong type are none; a moment on no row's day is dropped.
      {
          .answer = R"({"episode":7,"memories":[{"content":"养猫","category":"pets"},"x"],
"journal":[{"kind":"gift","occurred_at":"2026-10-03","summary":"花"}]})",
          .outcome = ScanOutcome::Ok,
          .event = "ok|1|f|0",
          .counts = "1|0|0",
      },
      {
          .answer = "{}",
          .outcome = ScanOutcome::Empty,
          .event = "empty|0|f|0",
          .counts = "0|0|0",
      },
      {
          .answer = "抱歉，这个我做不到。",
          .outcome = ScanOutcome::Failed,
          .event = "parse_error|0|f|0",
          .counts = "0|0|0",
      },
      {
          .answer = R"({"episode":"聊了)",
          .outcome = ScanOutcome::Failed,
          .event = "parse_error|0|f|0",
          .counts = "0|0|0",
      },
  };
  std::vector<Value> rules;
  rules.reserve(cases.size());
  for (const Case& one : cases) {
    rules.push_back(says(kScan, one.answer, std::format("gen-{}", rules.size())));
  }
  Bench bench(script(rules), kModels, chat());
  for (const Case& one : cases) {
    INFO(one.answer);
    bench.sql("TRUNCATE engine.relationship_scan_state, engine.relationship_episodes, "
              "engine.relationship_journal, engine.companion_memories, "
              "engine.relationship_scan_events;" +
              claimed());
    CHECK(scan(bench) == one.outcome);
    CHECK(bench.text("SELECT concat_ws('|', status, memories_written, episode_written, "
                     "journal_written) FROM engine.relationship_scan_events") == one.event);
    CHECK(written(bench) == one.counts);
    if (one.outcome == ScanOutcome::Failed) {
      CHECK(state_of(bench) == kUnsettled);
    } else {
      CHECK(state_of(bench).starts_with("10-01 16:30:00|1|0|f|"));
    }
  }
}

TEST_CASE("dreaming::the_third_failure_skips_the_span", "[db]") {
  Bench bench(script({says(kScan, "抱歉", "gen-bad", 2), refuses(kScan)}), kModels,
              chat() + claimed());
  const std::string claim_again = "UPDATE engine.relationship_scan_state SET claimed_at = now();";
  CHECK(scan(bench) == ScanOutcome::Failed);
  CHECK(state_of(bench) == kUnsettled);
  bench.sql(claim_again);
  CHECK(scan(bench) == ScanOutcome::Failed);
  CHECK(state_of(bench) == "10-01 15:29:59|3|2|f|0|0");
  CHECK_FALSE(bench.logged().contains("skipping the span"));
  bench.sql(claim_again);
  CHECK(scan(bench) == ScanOutcome::Failed);
  CHECK(state_of(bench) == "10-01 16:30:00|1|0|f|0|0");
  CHECK(bench.logged().contains(std::format(
      "WARN eros_engine_cpp::pipeline::dreaming::scan: dreaming scan failed 3 times in a row: "
      "skipping the span instance_id={} cursor_to=2026-10-01 16:30:00 UTC",
      kInstance)));
  CHECK(events(bench) == "scan|parse_error|fake/scan|f|4|0|f|0|gen-bad\n"
                         "scan|parse_error|fake/scan|f|4|0|f|0|gen-bad\n"
                         "scan|failed|-|f|4|0|f|0|-");
  CHECK(written(bench) == "0|0|0");
}

TEST_CASE("dreaming::a_scan_a_fallback_served", "[db]") {
  Bench bench(script({refuses(kScan), says("fake/spare", R"({"episode":"聊了搬家。"})", "gen-2")}),
              kModelsFallback, chat() + claimed());
  CHECK(scan(bench) == ScanOutcome::Ok);
  CHECK(events(bench) == "scan|ok|fake/spare|t|4|0|t|0|gen-2");
  CHECK(bench.logged().contains(std::format(
      "WARN eros_engine_cpp::pipeline::dreaming::scan: dreaming scan served by a fallback hop "
      "instance_id=Some({}) status=\"ok\" served_hop=Some(\"fake/spare\") journal_written=0",
      kInstance)));
}

// What the segment yielded would be lost if the cursor moved past it.
TEST_CASE("dreaming::what_fails_after_the_call_fails_the_scan", "[db]") {
  const std::string failed = "scan|failed|fake/scan|f|4|0|f|0|gen-scan";
  SECTION("the embedding call") {
    Bench bench(script({says(kScan, kAnswer, "gen-scan"), embeds(R"({"status":500})")}), kModels,
                chat() + claimed());
    CHECK(scan(bench) == ScanOutcome::Failed);
    CHECK(bench.logged().contains("dreaming scan: embed failed: "));
    CHECK(state_of(bench) == kUnsettled);
    CHECK(events(bench) == failed);
    CHECK(written(bench) == "0|0|0");
  }
  SECTION("a vector too few") {
    Bench bench(script({
                    says(kScan, kAnswer, "gen-scan"),
                    embeds(std::format(R"({{"body":{}}})", vectors(1))),
                }),
                kModels, chat() + claimed());
    CHECK(scan(bench) == ScanOutcome::Failed);
    CHECK(state_of(bench) == kUnsettled);
    CHECK(events(bench) == failed);
    CHECK(written(bench) == "0|0|0");
  }
  // The episode goes first, so that no memory is left to be written twice.
  SECTION("the episode write") {
    Bench bench(script({says(kScan, kAnswer, "gen-scan")}), kModels,
                chat() + claimed() +
                    "ALTER TABLE engine.relationship_episodes ADD CONSTRAINT refuse_episodes "
                    "CHECK (false) NOT VALID;");
    CHECK(scan(bench) == ScanOutcome::Failed);
    CHECK(state_of(bench) == kUnsettled);
    CHECK(events(bench) == failed);
    CHECK(written(bench) == "0|0|0");
  }
  SECTION("the owner read") {
    using namespace asio::experimental::awaitable_operators;
    Bench bench(script({says_late(kScan, kAnswer, "gen-scan", kDelay)}), kModels,
                chat() + claimed());
    CHECK(bench.run(dreaming::scan_instance(bench.state(), id(kInstance), at(kBound)) &&
                    bench.meanwhile(std::string(kScan),
                                    "ALTER TABLE engine.persona_instances RENAME TO "
                                    "persona_instances_gone;")) == ScanOutcome::Failed);
    CHECK(state_of(bench) == kUnsettled);
    CHECK(events(bench) == failed);
    CHECK(written(bench) == "0|0|0");
  }
}

// A memory or a moment that cannot be written costs itself alone.
TEST_CASE("dreaming::a_lost_memory_and_a_lost_moment", "[db]") {
  Bench bench(script({says(kScan, kAnswer, "gen-scan")}), kModels,
              chat() + claimed() +
                  "ALTER TABLE engine.companion_memories ADD CONSTRAINT no_memories CHECK (false) "
                  "NOT VALID; ALTER TABLE engine.relationship_journal ADD CONSTRAINT no_journal "
                  "CHECK (false) NOT VALID;");
  CHECK(scan(bench) == ScanOutcome::Ok);
  CHECK(events(bench) == "scan|ok|fake/scan|f|4|0|t|0|gen-scan");
  CHECK(state_of(bench) == "10-01 16:30:00|1|0|f|1|0");
  CHECK(bench.logged().contains("dreaming scan: memory write failed: "));
  CHECK(bench.logged().contains("dreaming scan: journal write failed: "));
}

// The claim goes while a provider is answering: nothing is written, and the paid call keeps its
// row.
TEST_CASE("dreaming::a_claim_lost_during_a_call", "[db]") {
  using namespace asio::experimental::awaitable_operators;
  const std::string empty = "scan|empty|fake/scan|f|4|0|f|0|gen-scan";
  const std::string seed = chat() + claimed();
  const auto late = [] { return script({says_late(kScan, kAnswer, "gen-scan", kDelay)}); };
  const auto job = [](const Bench& bench) {
    return dreaming::scan_instance(bench.state(), id(kInstance), at(kBound));
  };

  SECTION("released during the model's") {
    Bench bench(late(), kModels, seed);
    CHECK(bench.run(job(bench) && bench.meanwhile(std::string(kScan),
                                                  "UPDATE engine.relationship_scan_state "
                                                  "SET claimed_at = NULL;")) == ScanOutcome::Empty);
    CHECK(written(bench) == "0|0|0");
    CHECK(state_of(bench) == "10-01 15:29:59|3|0|f|0|0");
    CHECK(events(bench) == empty);
    CHECK(bench.logged().contains(std::format(
        "INFO eros_engine_cpp::pipeline::dreaming::scan: dreaming scan: claim gone before the "
        "writes, scan discarded instance_id=Some({})",
        kInstance)));
  }
  SECTION("released during the embedding's") {
    const std::string data = Value(vectors(2)).dump();
    Bench bench(script({
                    says(kScan, kAnswer, "gen-scan"),
                    embeds(std::format(R"({{"chunks":[{{"delay_ms":700,"data":{}}}]}})", data)),
                }),
                kModels, seed);
    CHECK(bench.run(job(bench) && bench.meanwhile(std::string(kEmbed),
                                                  "UPDATE engine.relationship_scan_state "
                                                  "SET claimed_at = NULL;")) == ScanOutcome::Empty);
    CHECK(bench.asked(kEmbed) == 1);
    CHECK(written(bench) == "0|0|0");
    CHECK(events(bench) == empty);
  }
  SECTION("the relationship archived") {
    Bench bench(late(), kModels, seed);
    CHECK(
        bench.run(job(bench) && once_asked(&bench, std::string(kScan),
                                           eros::store::repo::session_archive::archive_relationship(
                                               bench.pool(), id(kOwner), id(kInstance)))) ==
        ScanOutcome::Empty);
    CHECK(written(bench) == "0|0|0");
    CHECK(state_of(bench) == "none");
    CHECK(events(bench) == empty);
  }
  SECTION("the owner erased") {
    Bench bench(late(), kModels, seed);
    CHECK(bench.run(job(bench) && once_asked(&bench, std::string(kScan),
                                             eros::store::repo::erasure::erase_user(
                                                 bench.pool(), id(kOwner)))) == ScanOutcome::Empty);
    CHECK(written(bench) == "0|0|0");
    CHECK(state_of(bench) == "none");
  }
}

// What stops a scan while it writes.
constexpr std::string_view kRelease =
    "UPDATE engine.relationship_scan_state SET claimed_at = NULL;";
constexpr std::string_view kRefuse = "RAISE EXCEPTION 'refused';";
constexpr std::string_view kRefreshed =
    "UPDATE ON engine.relationship_scan_state FOR EACH ROW WHEN (OLD.claimed_at IS NOT NULL AND "
    "NEW.claimed_at IS NOT NULL)";

// The writes themselves are cut short. Three episodes wait, so one more would start an arc rewrite.
TEST_CASE("dreaming::a_scan_cut_short_among_its_writes", "[db]") {
  struct Case {
    std::string meddling;
    ScanOutcome outcome;
    std::string log;
    std::string event;
    std::string state;
    // Memories, episodes and journal rows, the three episodes of before among them.
    std::string written;
  };
  const std::vector<Case> cases{
      {
          .meddling = trigger(std::format("BEFORE {}", kRefreshed), kRefuse),
          .outcome = ScanOutcome::Failed,
          .log = "WARN eros_engine_cpp::pipeline::dreaming::scan: dreaming scan: claim check "
                 "failed: error returned from database: refused instance_id={}",
          .event = "scan|failed|fake/scan|f|4|0|f|0|gen-scan",
          // The claim is left to go stale.
          .state = "10-01 15:29:59|3|0|t|3|0",
          .written = "0|3|0",
      },
      {
          .meddling = trigger(std::format("AFTER {}", kRefreshed), kRelease),
          .outcome = ScanOutcome::Empty,
          .log = "INFO eros_engine_cpp::pipeline::dreaming::scan: dreaming scan: claim gone before "
                 "the episode write, scan discarded instance_id=Some({})",
          .event = "scan|empty|fake/scan|f|4|0|f|0|gen-scan",
          .state = "10-01 15:29:59|3|0|f|3|0",
          .written = "0|3|0",
      },
      {
          .meddling = trigger("BEFORE UPDATE OF scanned_through_at ON "
                              "engine.relationship_scan_state FOR EACH ROW",
                              kRefuse),
          .outcome = ScanOutcome::Failed,
          .log = "WARN eros_engine_cpp::pipeline::dreaming::scan: dreaming scan: cursor write "
                 "failed: error returned from database: refused instance_id={}",
          .event = "scan|failed|fake/scan|f|4|1|t|1|gen-scan",
          .state = "10-01 15:29:59|3|0|t|3|0",
          .written = "1|4|1",
      },
      {
          .meddling = trigger("AFTER INSERT ON engine.relationship_journal FOR EACH ROW", kRelease),
          .outcome = ScanOutcome::Empty,
          .log = "INFO eros_engine_cpp::pipeline::dreaming::scan: dreaming scan: claim gone before "
                 "the cursor moved, scan discarded instance_id=Some({})",
          .event = "scan|empty|fake/scan|f|4|1|t|1|gen-scan",
          .state = "10-01 15:29:59|3|0|f|3|0",
          .written = "1|4|1",
      },
  };
  for (const Case& one : cases) {
    Bench bench(script({says(kScan, kAnswer, "gen-scan")}), kModels,
                chat() + claimed() + episodes() + arc_counters(3, 0) + one.meddling);
    INFO(one.log);
    CHECK(scan(bench) == one.outcome);
    INFO(bench.logged());
    CHECK(bench.logged().contains(std::vformat(one.log, std::make_format_args(kInstance))));
    CHECK(events(bench) == one.event);
    CHECK(state_of(bench) == one.state);
    CHECK(written(bench) == one.written);
    CHECK(bench.asked(kArc) == 0);
    CHECK(arc_of(bench) == "none");
    CHECK(unfolded(bench) == (one.written.contains("|4|") ? "4" : "3"));
  }
}

TEST_CASE("dreaming::no_connection_is_held_during_a_call", "[db]") {
  using namespace asio::experimental::awaitable_operators;
  Bench bench(script({says_late(kScan, kAnswer, "gen-scan", kDelay)}), kModels, chat() + claimed());
  bool all_idle = false;
  const auto look = [](const Bench* of, bool* idle) -> asio::awaitable<void> {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await of->when_asked(std::string(kScan));
    *idle = of->pool().size() > 0 && of->pool().num_idle() == of->pool().size();
  };
  CHECK(bench.run(dreaming::scan_instance(bench.state(), id(kInstance), at(kBound)) &&
                  look(&bench, &all_idle)) == ScanOutcome::Ok);
  CHECK(all_idle);
}

TEST_CASE("dreaming::a_bound_behind_the_cursor_only_releases", "[db]") {
  Bench bench(script({}), kModels, chat() + claimed(1, "2026-10-01T17:00:00Z"));
  CHECK(scan(bench) == ScanOutcome::Empty);
  CHECK(state_of(bench) == "10-01 17:00:00|1|0|f|0|0");
  CHECK(events(bench).empty());
  // A relationship without a state has nothing to scan.
  CHECK(bench.run(dreaming::scan_instance(bench.state(), id(kOther), at(kBound))) ==
        ScanOutcome::Empty);
}

TEST_CASE("dreaming::a_stretch_with_nothing_to_read_costs_no_call", "[db]") {
  const std::string tags =
      message(1, kVoice, "assistant", "[laughs]", "2026-10-01T16:00:00Z", "voice") +
      message(2, kVoice, "assistant", "[sighs] [giggles]", "2026-10-01T16:00:05Z", "voice");
  Env env;
  SECTION("nothing but audio tags: past the last row") {
    Bench bench(script({}), kModels, tags + claimed());
    CHECK(scan(bench) == ScanOutcome::Empty);
    CHECK(state_of(bench) == "10-01 16:00:05|0|0|f|0|0");
    CHECK(bench.provider().requests().empty());
    CHECK(events(bench).empty());
  }
  SECTION("voice left out: up to the bound") {
    env.dreaming_voice_disabled = true;
    Bench bench(script({}), kModels, tags + claimed(), env);
    CHECK(scan(bench) == ScanOutcome::Empty);
    CHECK(state_of(bench) == "10-01 16:30:00|0|0|f|0|0");
    CHECK(bench.provider().requests().empty());
  }
}

TEST_CASE("dreaming::voice_rows_and_product_answers", "[db]") {
  const std::string rows =
      message(1, kText, "user", "TEXTLINE", "2026-10-01T16:00:00Z") +
      message(2, kText, "assistant", "QALINE", "2026-10-01T16:01:00Z", "product_qa") +
      message(3, kVoice, "user", "我 [laughs] VOICELINE", "2026-10-01T16:02:00Z", "voice") +
      message(4, kVoice, "assistant", "[giggles] VOICEREPLY", "2026-10-01T16:02:05Z", "voice");
  for (const bool disabled : {false, true}) {
    Env env;
    env.dreaming_voice_disabled = disabled;
    Bench bench(script({says(kScan, "{}", "gen-1")}), kModels, rows + claimed(), env);
    CHECK(scan(bench) == ScanOutcome::Empty);
    CHECK(asked(bench, kScan).at(1) == (disabled
                                            ? "[#1 2026-10-02 00:00] 用户：TEXTLINE"
                                            : "[#1 2026-10-02 00:00] 用户：TEXTLINE\n"
                                              "[#2 2026-10-02 00:02] 用户：我 [laughs] VOICELINE\n"
                                              "[#3 2026-10-02 00:02] AI：VOICEREPLY"));
  }
}

TEST_CASE("dreaming::a_capped_scan_leaves_the_tie_to_the_next", "[db]") {
  // 62 rows a minute apart but for the 60th and the 61st, which share a time stamp.
  const std::string rows = std::format(
      "INSERT INTO engine.chat_messages (session_id, role, content, sent_at) SELECT '{}', 'user', "
      "'<' || g || '>', '2026-10-01T10:00:00Z'::timestamptz + (g - (g >= 61)::int) * interval '1 "
      "minute' FROM generate_series(1, 62) g;",
      kText);
  Bench bench(script({says(kScan, "{}", "gen-1", 2)}), kModels,
              rows + claimed(62, "2026-10-01T10:00:00Z"));
  CHECK(scan(bench) == ScanOutcome::Empty);
  CHECK(state_of(bench) == "10-01 10:59:00|3|0|f|0|0");
  bench.sql("UPDATE engine.relationship_scan_state SET claimed_at = now();");
  CHECK(scan(bench) == ScanOutcome::Empty);
  CHECK(state_of(bench) == "10-01 11:01:00|0|0|f|0|0");
  const std::string last = asked(bench, kScan).at(1);
  CHECK(last.contains("<60>"));
  CHECK(last.contains("<62>"));
  CHECK_FALSE(last.contains("<59>"));
}

TEST_CASE("dreaming::an_unconfigured_scan_leaves_the_claim", "[db]") {
  Bench bench(script({}), "", chat() + claimed());
  CHECK(scan(bench) == ScanOutcome::Failed);
  CHECK(state_of(bench) == "10-01 15:29:59|3|0|t|0|0");
  CHECK(events(bench).empty());
}

TEST_CASE("dreaming::a_failed_read_releases_at_the_cursor", "[db]") {
  Bench bench(script({}), kModels,
              claimed() + "UPDATE engine.relationship_scan_state SET scan_failures = 2; ALTER "
                          "TABLE engine.chat_messages RENAME TO chat_messages_gone;");
  CHECK(scan(bench) == ScanOutcome::Failed);
  // Even the third failure in a row skips nothing that was never read.
  CHECK(state_of(bench) == "10-01 15:29:59|3|0|f|0|0");
  CHECK_FALSE(bench.logged().contains("skipping the span"));
}

// ─── The arc ───────────────────────────────────────────────────────────────────────────────────

namespace {

std::string arc_answer(std::size_t length) {
  std::string text;
  for (std::size_t i = 0; i < length; ++i) {
    text += "弧";
  }
  return std::format(R"({{"opening":"用户在一个雨夜第一次来找 AI 聊天。","arc":"{}"}})", text);
}

void rewrite(Bench& bench) { bench.run(dreaming::rewrite_arc(bench.state(), id(kInstance))); }

} // namespace

TEST_CASE("dreaming::the_fourth_episode_rewrites_the_arc", "[db]") {
  Bench bench(script({
                  says(kScan, R"({"episode":"用户向 AI 表白，AI 接受了。"})", "gen-scan"),
                  says(kArc, arc_answer(1000), "gen-arc-1"),
                  says(kArc, arc_answer(3), "gen-arc-2"),
              }),
              kModels, chat() + claimed() + episodes() + arc_counters(3, 0));
  CHECK(scan(bench) == ScanOutcome::Ok);
  const std::string read = asked(bench, kArc).at(1);
  CHECK(read.contains("这是第一版"));
  CHECK(read.contains("2026-09-10–2026-09-11"));
  CHECK(read.contains("用户向 AI 表白，AI 接受了。"));
  // The count restarted before the call; the refusal counts.
  CHECK(state_of(bench) == "10-01 16:30:00|1|0|f|0|1");
  CHECK(arc_of(bench) == "none");
  CHECK(unfolded(bench) == "4");
  CHECK(bench.logged().contains(
      std::format("arc rewrite rejected instance_id={} reject=TooLong", kInstance)));

  rewrite(bench);
  CHECK(arc_of(bench) == "用户在一个雨夜第一次来找 AI 聊天。|弧弧弧|-|10-01 16:30:00|gen-arc-2");
  CHECK(unfolded(bench) == "0");
  CHECK(state_of(bench) == "10-01 16:30:00|1|0|f|0|0");
  CHECK(events(bench) == "scan|ok|fake/scan|f|4|0|t|0|gen-scan\n"
                         "arc|rejected|fake/arc|f|0|0|f|0|gen-arc-1\n"
                         "arc|ok|fake/arc|f|0|0|f|0|gen-arc-2");
  // Without an episode to fold there is nothing to ask.
  rewrite(bench);
  CHECK(bench.asked(kArc) == 2);
}

TEST_CASE("dreaming::a_later_rewrite_keeps_the_opening", "[db]") {
  Bench bench(script({says(kArc, "```json\n" + arc_answer(3) + "\n```", "gen-arc")}), kModels,
              chat() + claimed() + episodes() +
                  std::format("INSERT INTO engine.relationship_arcs (instance_id, opening, arc, "
                              "folded_through) VALUES ('{}', '旧开场', '旧弧', "
                              "'2026-08-01T00:00:00Z');",
                              kInstance));
  rewrite(bench);
  CHECK(asked(bench, kArc).at(1).contains("旧弧"));
  CHECK(arc_of(bench) == "旧开场|弧弧弧|旧弧|09-20 03:00:00|gen-arc");
}

TEST_CASE("dreaming::the_third_failed_rewrite_folds_without_an_arc", "[db]") {
  Bench bench(script({refuses(kArc, 1), says(kArc, "抱歉", "gen-arc", 2)}), kModels,
              chat() + claimed() + episodes() + arc_counters(4, 0));
  rewrite(bench);
  CHECK(state_of(bench).ends_with("|0|1"));
  rewrite(bench);
  CHECK(state_of(bench).ends_with("|0|2"));
  CHECK(unfolded(bench) == "3");
  rewrite(bench);
  CHECK(state_of(bench).ends_with("|0|0"));
  CHECK(unfolded(bench) == "0");
  CHECK(arc_of(bench) == "none");
  CHECK(events(bench) == "arc|failed|-|f|0|0|f|0|-\n"
                         "arc|parse_error|fake/arc|f|0|0|f|0|gen-arc\n"
                         "arc|parse_error|fake/arc|f|0|0|f|0|gen-arc");
  CHECK(bench.logged().contains(std::format(
      "WARN eros_engine_cpp::pipeline::dreaming::scan: arc rewrite failed 3 times in a row: "
      "pending episodes folded without a new arc instance_id={} episodes=3",
      kInstance)));
}

TEST_CASE("dreaming::a_relationship_gone_during_a_rewrite", "[db]") {
  using namespace asio::experimental::awaitable_operators;
  const auto run = [](std::string sql) {
    auto bench =
        std::make_unique<Bench>(script({says_late(kArc, arc_answer(3), "gen-arc", kDelay)}),
                                kModels, chat() + claimed() + episodes() + arc_counters(4, 1));
    bench->run(dreaming::rewrite_arc(bench->state(), id(kInstance)) &&
               bench->meanwhile(std::string(kArc), std::move(sql)));
    return bench;
  };
  const auto gone = run("DELETE FROM engine.relationship_scan_state;");
  CHECK(arc_of(*gone) == "none");
  CHECK(unfolded(*gone) == "3");
  CHECK(events(*gone) == "arc|empty|fake/arc|f|0|0|f|0|gen-arc");
  // The count restarts before the call and the failures stay, so what a scan counts during it
  // starts anew.
  const auto counted =
      run("CREATE TABLE public.seen AS SELECT episodes_since_arc, arc_failures FROM "
          "engine.relationship_scan_state;");
  CHECK(counted->text("SELECT concat_ws('|', episodes_since_arc, arc_failures) FROM public.seen") ==
        "0|1");
  CHECK(arc_of(*counted) != "none");
  CHECK(state_of(*counted).ends_with("|0|0"));
}

// ─── The inline scan ───────────────────────────────────────────────────────────────────────────

namespace {

// `n` answered turns a minute apart, the first at 10:00 of 10-01: rows `2i + 1` and `2i + 2`.
std::string turns(int n) {
  std::string out;
  for (int i = 0; i < n; ++i) {
    out += message((2 * i) + 1, kText, "user", "嗯", std::format("2026-10-01T10:{:02}:00Z", i));
    out +=
        message((2 * i) + 2, kText, "assistant", "嗯嗯", std::format("2026-10-01T10:{:02}:30Z", i));
  }
  return out;
}

std::string waiting(int pending) {
  return claimed(pending, "2026-10-01T09:59:59Z") +
         "UPDATE engine.relationship_scan_state SET claimed_at = NULL;";
}

void inline_scan(Bench& bench, int pending, int turn) {
  bench.run(dreaming::scan_if_due(bench.state(), id(kInstance), {.pending_turns = pending},
                                  message_id((2 * turn) + 1), {message_id((2 * turn) + 2)}));
}

} // namespace

TEST_CASE("dreaming::the_inline_scan_reads_to_the_turns_last_row", "[db]") {
  Bench bench(script({says(kScan, R"({"episode":"两人聊了一会儿。"})", "gen-1")}), kModels,
              turns(21) + waiting(20));
  // One turn short.
  inline_scan(bench, scan_state::SCAN_K - 1, 19);
  CHECK(bench.asked(kScan) == 0);
  // A later turn, whose rows are there already, is not read by half.
  inline_scan(bench, scan_state::SCAN_K, 19);
  CHECK(bench.asked(kScan) == 1);
  CHECK(state_of(bench) == "10-01 10:19:30|0|0|f|1|0");
  // The count is stale: the claim reads it again and takes nothing.
  inline_scan(bench, scan_state::SCAN_K, 19);
  CHECK(bench.asked(kScan) == 1);
  CHECK(state_of(bench) == "10-01 10:19:30|0|0|f|1|0");
}

TEST_CASE("dreaming::the_inline_scan_is_off", "[db]") {
  const std::string kept = "10-01 09:59:59|20|0|f|0|0";
  {
    Env env;
    env.dreaming_tick = std::chrono::seconds(0);
    Bench bench(script({}), kModels, turns(20) + waiting(20), env);
    inline_scan(bench, scan_state::SCAN_K, 19);
    CHECK(state_of(bench) == kept);
  }
  Bench bench(script({}), "", turns(20) + waiting(20));
  inline_scan(bench, scan_state::SCAN_K, 19);
  CHECK(state_of(bench) == kept);
  CHECK(bench.provider().requests().empty());
}

// The inline scan of a turn and a sweep at the same time: one of them scans.
TEST_CASE("dreaming::two_workers_scan_once", "[db]") {
  using namespace asio::experimental::awaitable_operators;
  Env env;
  env.dreaming_idle_threshold = std::chrono::seconds(0);
  Bench bench(script({says_late(kScan, R"({"episode":"两人聊了一会儿。"})", "gen-1", kDelay)}),
              kModels, turns(20) + waiting(20), env);
  bench.run(dreaming::scan_if_due(bench.state(), id(kInstance), {.pending_turns = 20},
                                  message_id(39), {message_id(40)}) &&
                [](const Bench* of) -> asio::awaitable<void> {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await of->when_asked(std::string(kScan));
    const SweepTally tally = co_await dreaming::sweep_once(of->state());
    if (tally != SweepTally{}) {
      throw std::runtime_error("the sweep took a claimed relationship");
    }
  }(&bench));
  CHECK(bench.asked(kScan) == 1);
  CHECK(written(bench) == "0|1|0");
  CHECK(events(bench) == "scan|ok|fake/scan|f|40|0|t|0|gen-1");
}

// ─── The sweeper ───────────────────────────────────────────────────────────────────────────────

namespace {

// A relationship with three turns pending that has been idle for two hours, or is still talking.
std::string idle(std::string_view instance, bool still_talking = false) {
  return std::format(
      "INSERT INTO engine.relationship_scan_state (instance_id, scanned_through_at, live_from_at, "
      "pending_turns, last_turn_at) VALUES ('{0}', '2026-10-01T09:59:59Z', "
      "'2026-10-01T09:59:59Z', 3, now() - interval '{1}');",
      instance, still_talking ? "1 minute" : "2 hours");
}

std::string first_meeting(std::string_view instance, std::string_view key = "first_meet") {
  return std::format(
      "INSERT INTO engine.relationship_journal (instance_id, occurred_on, kind, realm, summary, "
      "source, dedup_key, recurrence) VALUES ('{}', '2026-10-01', 'first_meet', 'real', "
      "'第一次聊天', 'engine', '{}', 'monthly_then_yearly');",
      instance, key);
}

SweepTally sweep(Bench& bench) { return bench.run(dreaming::sweep_once(bench.state())); }

} // namespace

TEST_CASE("dreaming::a_sweep_scans_what_has_gone_idle", "[db]") {
  Bench bench(script({says(kScan, R"({"episode":"两人聊了一会儿。"})", "gen-1")}), kModels,
              turns(3) + idle(kInstance) + idle(kOther, true) + first_meeting(kInstance) +
                  first_meeting(kOther));
  CHECK(sweep(bench) == SweepTally{.embedded = 2, .ok = 1});
  CHECK(state_of(bench) == "10-01 10:02:30|0|0|f|1|0");
  CHECK(state_of(bench, kOther) == "10-01 09:59:59|3|0|f|0|0");
  CHECK(bench.asked(kEmbed) == 1);
  CHECK(bench.text("SELECT count(*)::text FROM engine.relationship_journal WHERE embedding IS "
                   "NULL") == "0");
  // Nothing is left to embed or to scan.
  CHECK(sweep(bench) == SweepTally{});
  CHECK(bench.provider().requests().size() == 2);
}

TEST_CASE("dreaming::a_sweep_reads_neither_archived_nor_group_rows", "[db]") {
  const std::string sessions = std::format(
      "INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel, archived) VALUES "
      "('00000000-0000-0000-0000-0000000000d3', '{0}', '{1}', 'text', true), "
      "('00000000-0000-0000-0000-0000000000d4', '{0}', NULL, 'group', false); INSERT INTO "
      "engine.chat_session_members (group_session_id, member_session_id) VALUES "
      "('00000000-0000-0000-0000-0000000000d4', '{2}');",
      kOwner, kInstance, kText);
  Bench bench(script({says(kScan, "{}", "gen-1")}), kModels,
              sessions + message(1, kText, "user", "TEXTLINE", "2026-10-01T10:00:00Z") +
                  message(2, "00000000-0000-0000-0000-0000000000d3", "user", "ARCHIVEDLINE",
                          "2026-10-01T10:01:00Z") +
                  message(3, "00000000-0000-0000-0000-0000000000d4", "user", "GROUPLINE",
                          "2026-10-01T10:02:00Z") +
                  message(4, kText, "user", "TEXTLINE", "2026-10-01T10:03:00Z") + idle(kInstance));
  CHECK(sweep(bench) == SweepTally{.empty = 1});
  // Without a time zone the stamps are UTC.
  CHECK(asked(bench, kScan).at(1) == "[#1 2026-10-01 10:00] 用户：TEXTLINE\n"
                                     "[#2 2026-10-01 10:03] 用户：TEXTLINE");
}

TEST_CASE("dreaming::journal_vectors_that_do_not_come", "[db]") {
  const std::string seed = first_meeting(kInstance) + first_meeting(kOther);
  const auto unembedded = [](Bench& bench) {
    return bench.text("SELECT count(*)::text FROM engine.relationship_journal WHERE embedding IS "
                      "NULL");
  };
  {
    Bench bench(script({embeds(std::format(R"({{"body":{}}})", vectors(1)))}), kModels, seed);
    CHECK(sweep(bench) == SweepTally{});
    CHECK(unembedded(bench) == "2");
    CHECK(bench.logged().contains(
        "WARN eros_engine_cpp::pipeline::dreaming: dreaming: journal embed "));
  }
  Bench bench(script({embeds(R"({"status":500})")}), kModels, seed + idle(kInstance));
  // The relationships are swept all the same: this one has nothing to read.
  CHECK(sweep(bench) == SweepTally{.empty = 1});
  CHECK(unembedded(bench) == "2");
  CHECK(bench.logged().contains("dreaming: journal embed failed: "));
}

// Claimed with the batch, but archived before its turn came: no call is made for it.
TEST_CASE("dreaming::a_sweep_skips_a_claim_that_is_gone", "[db]") {
  using namespace asio::experimental::awaitable_operators;
  Bench bench(script({says_late(kScan, "{}", "gen-1", kDelay), says(kScan, "{}", "gen-2")}),
              kModels,
              turns(3) + idle(kInstance) + idle(kOther) +
                  std::format("INSERT INTO engine.chat_sessions (id, user_id, "
                              "instance_id) VALUES "
                              "('00000000-0000-0000-0000-0000000000d5', "
                              "'00000000-0000-0000-0000-0000000000c2', '{}');",
                              kOther) +
                  message(91, "00000000-0000-0000-0000-0000000000d5", "user", "嗯",
                          "2026-10-01T10:00:00Z"));
  // Whichever is scanned first, the other is still claimed when the model is asked.
  const SweepTally tally =
      bench.run(dreaming::sweep_once(bench.state()) &&
                bench.meanwhile(std::string(kScan), "DELETE FROM engine.relationship_scan_state;"));
  CHECK(tally == SweepTally{.empty = 1, .skipped = 1});
  CHECK(bench.asked(kScan) == 1);
}
