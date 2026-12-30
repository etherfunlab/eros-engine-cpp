// SPDX-License-Identifier: MIT
// `backfill-dreaming`: its flags, the cut of a history into segments, the plan and the run of it,
// and a run against a live scan.
#include "backfill.hpp"
#include "config/env.hpp"
#include "pipeline/dreaming.hpp"
#include "pipeline/dreaming/scan.hpp"
#include "support/pipeline_test.hpp"
#include "support/repo_test.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/scan_state.hpp"

#include <boost/asio/experimental/awaitable_operators.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace backfill = eros::server::backfill;
namespace dreaming = eros::server::pipeline::dreaming;
using backfill::BackfillArgs;
using backfill::InstancePlan;
using backfill::parse_args;
using backfill::Segment;
using backfill::segments;
using backfill::Tally;
using eros::core::Duration;
using eros::core::Timestamp;
using eros::core::Value;
using eros::server::config::Env;
using eros::server::testing::Bench;
using eros::server::testing::refuses;
using eros::server::testing::says;
using eros::server::testing::says_late;
using eros::server::testing::script;
using eros::server::testing::trigger;
using eros::store::repo::scan_state::BackfillRow;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;

constexpr std::string_view kInstance = "00000000-0000-0000-0000-0000000000b1";
constexpr std::string_view kOther = "00000000-0000-0000-0000-0000000000b2";
constexpr std::string_view kText = "00000000-0000-0000-0000-0000000000d1";
constexpr std::string_view kLater = "00000000-0000-0000-0000-0000000000d3";
constexpr std::string_view kOtherText = "00000000-0000-0000-0000-0000000000d4";
constexpr std::string_view kScan = "fake/scan";
constexpr std::string_view kModels = R"(
[tasks.dreaming_scan]
model = "fake/scan"
filter_prompt = "p"
)";
constexpr std::string_view kAnswer =
    R"({"memories":[{"content":"用户喜欢猫","category":"preference"}],"episode":"两人聊了很久。"})";

// Row `i` of a history, a minute apart.
Timestamp minute(std::int64_t i) { return at("2026-09-01T00:00:00Z") + Duration::minutes(i); }

std::vector<BackfillRow> window(std::size_t n, const std::function<bool(std::size_t)>& assistant) {
  std::vector<BackfillRow> out;
  out.reserve(n);
  for (std::size_t i = 0; i < n; ++i) {
    out.push_back({
        .sent_at = minute(static_cast<std::int64_t>(i)),
        .assistant = assistant(i),
        .unextracted = true,
    });
  }
  return out;
}

// Rows `from` to `to - 1` of the history, the user's first and then in turns, each saying `<i>`.
std::string history(std::string_view session, int from, int to) {
  return std::format(
      "INSERT INTO engine.chat_messages (session_id, role, content, sent_at) SELECT '{}', CASE "
      "WHEN g % 2 = 0 THEN 'user' ELSE 'assistant' END, '<' || g || '>', "
      "'2026-09-01T00:00:00Z'::timestamptz + g * interval '1 minute' FROM generate_series({}, {}) "
      "g;",
      session, from, to - 1);
}

// Text sessions beside the seed's: another of the same relationship, and the other one's.
std::string sessions() {
  return std::format("INSERT INTO engine.chat_sessions (id, user_id, instance_id) VALUES ('{}', "
                     "'00000000-0000-0000-0000-0000000000c1', '{}'), ('{}', "
                     "'00000000-0000-0000-0000-0000000000c2', '{}');",
                     kLater, kInstance, kOtherText, kOther);
}

// A relationship that live scanning opened, its cursor at row `cursor`.
std::string opened(int cursor, int pending) {
  return std::format(
      "INSERT INTO engine.relationship_scan_state (instance_id, scanned_through_at, live_from_at, "
      "pending_turns, last_turn_at, scan_failures) SELECT '{}', t, t, {}, "
      "'2026-09-02T00:00:00Z', 1 FROM (SELECT '2026-09-01T00:00:00Z'::timestamptz + {} * interval "
      "'1 minute' AS t);",
      kInstance, pending, cursor);
}

std::vector<InstancePlan> planned(Bench& bench, const BackfillArgs& args = {}) {
  auto plans = bench.run(backfill::plan(bench.pool(), args, true));
  REQUIRE(plans.has_value());
  return *plans;
}

Tally run(Bench& bench, const std::vector<InstancePlan>& plans) {
  return bench.run(backfill::run(bench.state(), plans));
}

// The minutes of the live cursor and of the backfill's mark, pending turns, failures, whether it
// is claimed, episodes since the arc.
std::string state_of(Bench& bench) {
  return bench.text(std::format(
      "SELECT COALESCE((SELECT concat_ws('|', to_char(scanned_through_at AT TIME ZONE 'UTC', "
      "'HH24:MI'), COALESCE(to_char(backfilled_through_at AT TIME ZONE 'UTC', 'HH24:MI'), '-'), "
      "pending_turns, scan_failures, claimed_at IS NOT NULL, episodes_since_arc) FROM "
      "engine.relationship_scan_state WHERE instance_id = '{}'), 'none')",
      kInstance));
}

std::string events(Bench& bench) {
  return bench.text("SELECT COALESCE(string_agg(concat_ws('|', kind, status, rows_covered, "
                    "memories_written, episode_written), E'\\n' ORDER BY id), '') FROM "
                    "engine.relationship_scan_events");
}

// The transcript of the call `index`.
std::string transcript(const Bench& bench, std::size_t index) {
  std::vector<std::string> out;
  for (const Value& request : bench.provider().requests()) {
    if (request["body"].value("model", "") == kScan) {
      out.push_back(request["body"]["messages"][1]["content"].get<std::string>());
    }
  }
  return out.at(index);
}

} // namespace

TEST_CASE("backfill::flags") {
  const auto parse = [](const std::vector<std::string_view>& args) { return parse_args(args); };
  const auto refused = [&](const std::vector<std::string_view>& args) {
    const auto parsed = parse(args);
    return parsed ? "parsed" : parsed.error();
  };
  CHECK(parse({}) == BackfillArgs{});
  // A relationship named on its own needs no floor.
  CHECK(parse({"--instance", kInstance}) == BackfillArgs{.min_rows = 1, .instance = id(kInstance)});
  CHECK(parse({"--dry-run", "--min-rows", "5", "--limit", "10", "--instance", kInstance}) ==
        BackfillArgs{.dry_run = true, .min_rows = 5, .limit = 10, .instance = id(kInstance)});
  // The last of a repeated flag holds, as does what `u32::from_str` takes.
  CHECK(parse({"--limit", "3", "--limit", "+0"}) == BackfillArgs{.limit = 0});
  CHECK(parse({"--min-rows", "4294967295"}) == BackfillArgs{.min_rows = 4'294'967'295});

  CHECK(refused({"--force"}) == "unknown flag: --force");
  CHECK(refused({"--limit=3"}) == "unknown flag: --limit=3");
  CHECK(refused({"--limit"}) == "--limit needs a value");
  CHECK(refused({"--limit", "-1"}) == "--limit: not a count: -1");
  CHECK(refused({"--min-rows", "4294967296"}) == "--min-rows: not a count: 4294967296");
  CHECK(refused({"--min-rows", "--dry-run"}) == "--min-rows: not a count: --dry-run");
  CHECK(refused({"--instance", "nope"}) == "--instance: not a UUID: nope");
}

TEST_CASE("backfill::segments") {
  using Cut = std::vector<Segment>;
  const auto odd = [](std::size_t i) { return i % 2 == 1; };
  const auto even = [](std::size_t i) { return i % 2 == 0; };
  const auto never = [](std::size_t) { return false; };
  CHECK(segments({}).empty());
  CHECK(segments(window(60, odd)) == Cut{{.start = 0, .end = 60}});
  CHECK(segments(window(61, odd)) == Cut{{.start = 0, .end = 60}, {.start = 60, .end = 61}});
  // A full one ends on its last reply.
  CHECK(segments(window(70, even)) == Cut{{.start = 0, .end = 59}, {.start = 59, .end = 70}});
  // The reply at the cap shares its time stamp with the next row: the cut goes back to the one
  // before it.
  auto tied = window(70, odd);
  tied[60].sent_at = tied[59].sent_at;
  CHECK(segments(tied) == Cut{{.start = 0, .end = 58}, {.start = 58, .end = 70}});
  // No reply: the tie alone decides.
  CHECK(segments(window(70, never)) == Cut{{.start = 0, .end = 60}, {.start = 60, .end = 70}});
  auto tail = window(70, never);
  tail[60].sent_at = tail[59].sent_at;
  CHECK(segments(tail) == Cut{{.start = 0, .end = 59}, {.start = 59, .end = 70}});
  // One time stamp longer than the cap is read once, and the rest of it lies behind the cursor.
  auto burst = window(66, never);
  for (std::size_t i = 0; i < 65; ++i) {
    burst[i].sent_at = minute(0);
  }
  CHECK(segments(burst) == Cut{{.start = 0, .end = 60}, {.start = 65, .end = 66}});

  const auto rows = window(500, [](std::size_t i) { return i % 4 == 3; });
  const auto cut = segments(rows);
  CHECK(cut.front().start == 0);
  CHECK(cut.back().end == 500);
  for (std::size_t i = 0; i + 1 < cut.size(); ++i) {
    CHECK(cut[i].end == cut[i + 1].start);
    CHECK(cut[i].end - cut[i].start <= 60);
    CHECK(rows[cut[i].end - 1].assistant);
  }
}

TEST_CASE("backfill::the_plan_as_printed") {
  CHECK(backfill::render_plan({}) ==
        "instance_id                               rows  segments\n"
        "0 relationships, 0 rows: 0 scan calls, about 0 arc rewrites\n");
  const std::vector<InstancePlan> plans{
      {.instance_id = id(kInstance), .rows = 1234, .segments = 21, .arc_rewrites = 5},
      {.instance_id = id(kOther), .rows = 20, .segments = 1, .arc_rewrites = 0},
  };
  CHECK(backfill::render_plan(plans) ==
        "instance_id                               rows  segments\n"
        "00000000-0000-0000-0000-0000000000b1      1234        21\n"
        "00000000-0000-0000-0000-0000000000b2        20         1\n"
        "2 relationships, 1254 rows: 22 scan calls, about 5 arc rewrites\n");
}

TEST_CASE("backfill::a_run_makes_the_calls_the_plan_counted", "[db]") {
  Bench bench(script({says(kScan, kAnswer, "gen-1", 9)}), kModels,
              sessions() + history(kText, 0, 130) + history(kOtherText, 0, 5));
  const auto plans = planned(bench);
  // The relationship of five rows is under the floor.
  CHECK(plans == std::vector<InstancePlan>{
                     {.instance_id = id(kInstance), .rows = 130, .segments = 3, .arc_rewrites = 0},
                 });
  CHECK(planned(bench, {.min_rows = 1, .limit = 0}).empty());
  CHECK(planned(bench, {.min_rows = 1, .limit = 1}).size() == 1);
  CHECK(planned(bench, {.min_rows = 1, .instance = id(kOther)}).at(0).rows == 5);
  // Planning writes nothing and asks nobody.
  CHECK(state_of(bench) == "none");
  CHECK(bench.provider().requests().empty());

  CHECK(run(bench, plans) == Tally{.ok = 3});
  CHECK(bench.asked(kScan) == 3);
  // The state is opened with its cursor at the newest row.
  CHECK(state_of(bench) == "02:09|02:09|0|0|f|3");
  CHECK(events(bench) == "backfill|ok|60|1|t\nbackfill|ok|60|1|t\nbackfill|ok|10|1|t");
  // Nothing is left for a second run.
  CHECK(planned(bench, {.min_rows = 1, .instance = id(kInstance)}).empty());
  CHECK(run(bench, plans) == Tally{});
  // The backfill knows no time zone: the next live turn journals the first meeting.
  CHECK(bench.text("SELECT count(*)::text FROM engine.relationship_journal") == "0");
}

TEST_CASE("backfill::the_plan_counts_the_episodes_that_wait", "[db]") {
  Bench bench(script({}), kModels,
              history(kText, 0, 61) + opened(60, 0) +
                  "UPDATE engine.relationship_scan_state SET episodes_since_arc = 2;");
  const auto plans = planned(bench);
  REQUIRE(plans.size() == 1);
  CHECK(plans[0].segments == 2);
  CHECK(plans[0].arc_rewrites == 1);
}

// What the retired memory sweeper has extracted is in the profile layer once already.
TEST_CASE("backfill::extracted_segments_give_no_memories", "[db]") {
  Bench bench(script({says(kScan, kAnswer, "gen-1", 2)}), kModels,
              sessions() + history(kText, 0, 60) + history(kLater, 60, 64) +
                  std::format("UPDATE engine.chat_sessions SET classified_at = "
                              "'2026-09-01T01:40:00Z' WHERE id = '{}'; UPDATE "
                              "engine.chat_sessions SET classified_at = '2026-08-31T23:59:00Z' "
                              "WHERE id = '{}';",
                              kText, kLater));
  CHECK(run(bench, planned(bench)) == Tally{.ok = 2});
  CHECK(bench.text("SELECT string_agg(session_id::text, ',') FROM engine.companion_memories") ==
        kLater);
  CHECK(events(bench) == "backfill|ok|60|0|t\nbackfill|ok|4|1|t");
}

TEST_CASE("backfill::a_failed_segment_is_where_the_next_run_starts", "[db]") {
  Bench bench(
      script({says(kScan, kAnswer, "gen-1"), refuses(kScan, 1), says(kScan, kAnswer, "gen-2")}),
      kModels, history(kText, 0, 70));
  CHECK(run(bench, planned(bench)) == Tally{.ok = 1, .failed = 1});
  CHECK(state_of(bench) == "01:09|00:59|0|0|f|1");
  CHECK(events(bench) == "backfill|ok|60|1|t\nbackfill|failed|10|0|f");
  // Ten rows are under the floor.
  CHECK(planned(bench).empty());
  const auto rest = planned(bench, {.min_rows = 1});
  REQUIRE(rest.size() == 1);
  CHECK((rest[0].rows == 10 && rest[0].segments == 1));
  CHECK(run(bench, rest) == Tally{.ok = 1});
  const std::string read = transcript(bench, 2);
  CHECK(read.contains("<60>"));
  CHECK(read.contains("<69>"));
  CHECK_FALSE(read.contains("<59>"));
  CHECK(state_of(bench) == "01:09|01:09|0|0|f|2");
}

TEST_CASE("backfill::it_leaves_live_scanning_alone", "[db]") {
  // Thirty rows of history, then a live turn.
  Bench bench(script({says(kScan, kAnswer, "gen-1")}), kModels,
              history(kText, 0, 31) + opened(29, 3));
  const auto plans = planned(bench);
  REQUIRE(plans.size() == 1);
  CHECK((plans[0].rows == 30 && plans[0].segments == 1));

  bench.sql("UPDATE engine.relationship_scan_state SET claimed_at = now();");
  CHECK(run(bench, plans) == Tally{.skipped = 1});
  CHECK(bench.logged().contains(std::format(
      "INFO eros_engine_cpp::backfill: backfill: claimed by a scan or gone; left to the next run "
      "instance_id={}",
      kInstance)));
  CHECK(bench.asked(kScan) == 0);
  bench.sql("UPDATE engine.relationship_scan_state SET claimed_at = NULL;");

  CHECK(run(bench, plans) == Tally{.ok = 1});
  CHECK_FALSE(transcript(bench, 0).contains("<30>"));
  CHECK(state_of(bench) == "00:29|00:29|3|1|f|1");
  CHECK(bench.text("SELECT concat_ws('|', last_turn_at = '2026-09-02T00:00:00Z', last_scanned_at "
                   "IS NULL) FROM engine.relationship_scan_state") == "t|t");
}

// A live scan has read past the history: the backfill still reads what came before it, and no more.
TEST_CASE("backfill::what_live_scanning_read_is_not_read_again", "[db]") {
  Bench bench(script({says(kScan, kAnswer, "gen-1", 2)}), kModels,
              history(kText, 0, 34) + opened(29, 2) +
                  "UPDATE engine.relationship_scan_state SET claimed_at = now();");
  CHECK(bench.run(dreaming::scan_instance(bench.state(), id(kInstance), minute(33))) ==
        dreaming::ScanOutcome::Ok);
  const auto plans = planned(bench);
  REQUIRE(plans.size() == 1);
  CHECK((plans[0].rows == 30 && plans[0].segments == 1));
  CHECK(run(bench, plans) == Tally{.ok = 1});
  const std::string read = transcript(bench, 1);
  CHECK(read.contains("<29>"));
  CHECK_FALSE(read.contains("<30>"));
  CHECK(state_of(bench) == "00:33|00:29|0|0|f|2");
  CHECK(bench.text("SELECT string_agg(to_char(ended_at AT TIME ZONE 'UTC', 'HH24:MI'), ',' ORDER "
                   "BY ended_at) FROM engine.relationship_episodes") == "00:29,00:33");
}

TEST_CASE("backfill::a_segment_whose_claim_goes_stops_the_run", "[db]") {
  using namespace boost::asio::experimental::awaitable_operators;
  Bench bench(script({says_late(kScan, kAnswer, "gen-1", std::chrono::milliseconds(700))}), kModels,
              history(kText, 0, 70));
  const auto plans = planned(bench);
  const Tally tally =
      bench.run(backfill::run(bench.state(), plans) &&
                bench.meanwhile(std::string(kScan),
                                "UPDATE engine.relationship_scan_state SET claimed_at = NULL;"));
  CHECK(tally == Tally{.failed = 1});
  // The rest waits for the next run.
  CHECK(bench.asked(kScan) == 1);
  CHECK(state_of(bench) == "01:09|-|0|0|f|0");
  CHECK(bench.text("SELECT count(*)::text FROM engine.relationship_episodes") == "0");
  CHECK(events(bench) == "backfill|empty|60|0|f");
}

// A segment cut short among its writes stops the run before the second one. Three episodes are
// counted, so one more would start an arc rewrite.
TEST_CASE("backfill::a_segment_cut_short_among_its_writes_stops_the_run", "[db]") {
  constexpr std::string_view refresh =
      "UPDATE ON engine.relationship_scan_state FOR EACH ROW WHEN (OLD.claimed_at IS NOT NULL AND "
      "NEW.claimed_at IS NOT NULL)";
  constexpr std::string_view release =
      "UPDATE engine.relationship_scan_state SET claimed_at = NULL;";
  constexpr std::string_view refuse = "RAISE EXCEPTION 'refused';";
  struct Case {
    std::string meddling;
    std::string log;
    std::string event;
    std::string written;
  };
  const std::vector<Case> cases{
      {
          .meddling = trigger(std::format("BEFORE {}", refresh), refuse),
          .log = "claim check failed: error returned from database: refused",
          .event = "backfill|failed|60|0|f",
          .written = "0|0",
      },
      {
          .meddling = trigger(std::format("AFTER {}", refresh), release),
          .log = "claim gone before the episode write, scan discarded",
          .event = "backfill|empty|60|0|f",
          .written = "0|0",
      },
      {
          .meddling = trigger("BEFORE UPDATE OF backfilled_through_at ON "
                              "engine.relationship_scan_state FOR EACH ROW",
                              refuse),
          .log = "cursor write failed: error returned from database: refused",
          .event = "backfill|failed|60|1|t",
          .written = "1|1",
      },
      {
          .meddling = trigger("AFTER INSERT ON engine.relationship_episodes FOR EACH ROW", release),
          .log = "claim gone before the cursor moved, scan discarded",
          .event = "backfill|empty|60|1|t",
          .written = "1|1",
      },
  };
  for (const Case& one : cases) {
    Bench bench(script({says(kScan, kAnswer, "gen-1")}),
                std::format("{}[tasks.arc_rewrite]\nmodel = \"fake/arc\"\n", kModels),
                history(kText, 0, 70) + opened(69, 0) +
                    "UPDATE engine.relationship_scan_state SET episodes_since_arc = 3;" +
                    one.meddling);
    const auto plans = planned(bench);
    const Tally tally = run(bench, plans);
    INFO(one.log << '\n' << bench.logged());
    CHECK(tally == Tally{.failed = 1});
    CHECK(bench.asked(kScan) == 1);
    CHECK(bench.asked("fake/arc") == 0);
    CHECK(bench.logged().contains("dreaming scan: " + one.log));
    CHECK(events(bench) == one.event);
    // The mark has not moved, and the run has given its claim back.
    CHECK(state_of(bench) == "01:09|-|0|1|f|3");
    CHECK(bench.text("SELECT concat_ws('|', (SELECT count(*) FROM engine.companion_memories), "
                     "(SELECT count(*) FROM engine.relationship_episodes))") == one.written);
  }
}

// A live turn's scan during the backfill of the same relationship waits for the segment to end.
TEST_CASE("backfill::a_live_scan_waits_for_the_segment", "[db]") {
  using namespace boost::asio::experimental::awaitable_operators;
  Env env;
  env.dreaming_idle_threshold = std::chrono::seconds(0);
  Bench bench(script({
                  says_late(kScan, kAnswer, "gen-1", std::chrono::milliseconds(700)),
                  says(kScan, kAnswer, "gen-2"),
              }),
              kModels, history(kText, 0, 34) + opened(29, 3), env);
  dreaming::SweepTally during;
  const auto sweep = [](const Bench* of,
                        dreaming::SweepTally* tally) -> boost::asio::awaitable<void> {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await of->when_asked(std::string(kScan));
    *tally = co_await dreaming::sweep_once(of->state());
  };
  CHECK(bench.run(backfill::run(bench.state(), planned(bench)) && sweep(&bench, &during)) ==
        Tally{.ok = 1});
  CHECK(during == dreaming::SweepTally{});
  CHECK(bench.run(dreaming::sweep_once(bench.state())) == dreaming::SweepTally{.ok = 1});
  CHECK(transcript(bench, 1).starts_with("[#1 2026-09-01 00:30]"));
  CHECK(state_of(bench) == "00:33|00:29|1|0|f|2");
}

// The first live turn after a backfill dates the first meeting in its own time zone.
TEST_CASE("backfill::the_next_live_turn_journals_the_first_meeting", "[db]") {
  Bench bench(script({says(kScan, kAnswer, "gen-1")}), kModels, history(kText, 0, 30));
  CHECK(run(bench, planned(bench)) == Tally{.ok = 1});
  bench.sql(std::format("INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) "
                        "VALUES ('00000000-0000-0000-0000-0000000000e1', '{}', 'user', '<30>', "
                        "'2026-09-01T00:30:00Z');",
                        kText));
  const auto bumped = bench.run(dreaming::bump_relationship(
      bench.pool(), id(kInstance), id("00000000-0000-0000-0000-0000000000e1"),
      eros::core::tz::Zone::from_name("America/Los_Angeles").value()));
  CHECK((must(bumped).pending_turns == 1 && !must(bumped).created));
  CHECK(bench.text("SELECT string_agg(kind || ' ' || occurred_on, ',') FROM "
                   "engine.relationship_journal") == "first_meet 2026-08-31");
}
