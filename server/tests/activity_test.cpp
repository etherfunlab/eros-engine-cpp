// SPDX-License-Identifier: MIT
// Dates: how the judge's reply is read, what a settlement writes and that it writes it once, and
// the two ways a client reaches one: the end route, and a send after the clock ran out.
#include "app_state.hpp"
#include "error.hpp"
#include "pipeline/activity.hpp"
#include "prompt/judge.hpp"
#include "support/app_test.hpp"
#include "support/background.hpp"
#include "support/fake_provider.hpp"
#include "support/lock_test.hpp"
#include "support/pipeline_test.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/route_server.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/episode.hpp"
#include "eros/store/repo/erasure.hpp"
#include "eros/store/repo/journal.hpp"
#include "eros/store/repo/session_archive.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace activity = eros::server::pipeline::activity;
namespace asio = boost::asio;
namespace core = eros::core;
namespace repo = eros::store::repo;
using activity::DateMoment;
using activity::DateVerdict;
using activity::Settlement;
using core::Value;
using eros::server::AppError;
using eros::server::testing::bearer;
using eros::server::testing::Bench;
using eros::server::testing::provider_state;
using eros::server::testing::refuses;
using eros::server::testing::Reply;
using eros::server::testing::RouteServer;
using eros::server::testing::says;
using eros::server::testing::says_late;
using eros::server::testing::script;
using eros::store::testing::at;
using eros::store::testing::finished;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::until_waiting;
using Settled = std::expected<Settlement, AppError>;

constexpr std::string_view kUser = "00000000-0000-0000-0000-0000000000c1";
constexpr std::string_view kInstance = "00000000-0000-0000-0000-0000000000b1";
constexpr std::string_view kSession = "00000000-0000-0000-0000-0000000000d1";
constexpr std::string_view kSub = "00000000-0000-0000-0000-0000000000d5";
constexpr std::string_view kDate = "00000000-0000-0000-0000-0000000000a5";
constexpr std::string_view kInvite = "00000000-0000-0000-0000-000000000010";
// After the scene's date has ended.
constexpr std::string_view kNow = "2026-11-12T18:45:00Z";

// The evaluator's section alone, whose model judges dates too.
constexpr std::string_view kModels = "[tasks.affinity_evaluation]\nmodel = \"judge\"\n";

constexpr std::string_view kJudgeReply = R"({"warmth": 3,
  "trust": {"grade": 2, "direction": "up"}, "intrigue": {"grade": 1, "direction": "up"},
  "intimacy": {"grade": 2, "direction": "up"}, "tension": {"grade": 0, "direction": "up"},
  "patience": 3, "reason": "他今天很用心",
  "episode": "用户和AI去海边散步，聊到了小时候。",
  "moments": [
    {"kind": "promise", "summary": "用户答应下次带AI去看日出", "due_on": "2026-11-20"},
    {"kind": "confession", "summary": "用户说喜欢AI"}
  ]})";

std::string repeated(std::string_view text, std::size_t times) {
  std::string out;
  for (std::size_t i = 0; i < times; ++i) {
    out += text;
  }
  return out;
}

// ─── The scene ─────────────────────────────────────────────────────────────────────────────────

// The text session with an affinity row and the user's time zone (Taipei), the invitation and her
// two-row answer, the one-hour date it opened at `start` (SQL), and `turns` answered turns in the
// sub-session, two minutes apart. The rows of turn n are `...1<n>01` and `...1<n>02`.
std::string scene(int turns, std::string_view start = "'2026-11-12T17:30:00Z'::timestamptz") {
  return std::format(R"(
INSERT INTO engine.companion_affinity (id, session_id, user_id, instance_id)
VALUES ('00000000-0000-0000-0000-0000000000aa', '{0}', '{1}', '{2}');
INSERT INTO engine.relationship_scan_state
  (instance_id, scanned_through_at, live_from_at, user_timezone)
VALUES ('{2}', {3}, {3}, 'Asia/Taipei');
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, user_message_id, metadata)
VALUES
  ('{4}', '{0}', 'user', '去海边走走吧', {3} - interval '10 seconds', NULL,
   '{{"action": {{"type": "date", "place": "海边", "content": "散步", "duration": "short"}}}}'),
  ('00000000-0000-0000-0000-000000000011', '{0}', 'assistant', '好呀',
   {3} - interval '5 seconds', '{4}', NULL),
  ('00000000-0000-0000-0000-000000000012', '{0}', 'assistant', '等我换件衣服', {3}, '{4}', NULL);
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel)
VALUES ('{5}', '{1}', '{2}', 'activity');
INSERT INTO engine.persona_events
  (id, instance_id, session_id, event_key, kind, started_at, ends_at)
VALUES ('00000000-0000-0000-0000-0000000000ea', '{2}', '{0}', 'activity:1', 'on_a_date', {3},
        {3} + interval '1 hour');
INSERT INTO engine.activities
  (id, session_id, sub_session_id, message_id, event_id, duration, place, content)
VALUES ('{6}', '{0}', '{5}', '{4}', '00000000-0000-0000-0000-0000000000ea', 'short', '海边',
        '散步');
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, user_message_id)
SELECT ('00000000-0000-0000-0000-000000' || 1000 + n || '01')::uuid, '{5}', 'user',
       '第' || n || '句', {3} + make_interval(mins => 1 + 2 * n), NULL
  FROM generate_series(0, {7}) n;
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, user_message_id)
SELECT ('00000000-0000-0000-0000-000000' || 1000 + n || '02')::uuid, '{5}', 'assistant',
       '回你第' || n || '句', {3} + make_interval(mins => 1 + 2 * n, secs => 30),
       ('00000000-0000-0000-0000-000000' || 1000 + n || '01')::uuid
  FROM generate_series(0, {7}) n;
)",
                     kSession, kUser, kInstance, start, kInvite, kSub, kDate, turns - 1);
}

asio::awaitable<Settled> settle(const Bench& bench, std::string_view now = kNow) {
  return activity::settle(bench.state(), id(kDate), at(now));
}

// What a settlement leaves: the parent's `activity` events, episodes, journal rows, and the stamp.
// The row of a tier first reached is not counted, nor that of the first meeting, which a turn's
// background work writes.
constexpr std::string_view kLeft = R"(
SELECT concat_ws('|',
  (SELECT count(*) FROM engine.companion_affinity_events e
     JOIN engine.companion_affinity a ON a.id = e.affinity_id WHERE e.event_type = 'activity'),
  (SELECT count(*) FROM engine.relationship_episodes),
  (SELECT count(*) FROM engine.relationship_journal WHERE kind NOT IN ('tier_reached', 'first_meet')),
  (SELECT coalesce(to_char(settled_at AT TIME ZONE 'UTC', 'YYYY-MM-DD HH24:MI:SS'), '-')
     FROM engine.activities))
)";
std::string left(Bench& bench) { return bench.text(std::string(kLeft)); }

// The committed deltas of a settlement, as text that differs when any of them does.
std::string deltas_of(const Settlement& settled) {
  const auto& deltas = must(settled.deltas);
  const core::AffinityDeltas& e = deltas.effective;
  return std::format("{} {} {} {} {} {} | {} {}", e.warmth, e.trust, e.intrigue, e.intimacy,
                     e.patience, e.tension, deltas.lines.bond, deltas.lines.chemistry);
}

// The chat calls' bodies.
std::vector<Value> judge_calls(const Bench& bench) {
  std::vector<Value> out;
  for (const Value& request : bench.provider().requests()) {
    out.push_back(request["body"]);
  }
  return out;
}

// ─── The judge's reply ─────────────────────────────────────────────────────────────────────────

TEST_CASE("activity::a_full_reply_parses") {
  const DateVerdict verdict =
      activity::parse_date_verdict("好的\n```json\n"
                                   R"({"warmth": 3, "trust": {"grade": 2, "direction": "up"},
          "intrigue": {"grade": 1, "direction": "up"},
          "intimacy": {"grade": 2, "direction": "up"},
          "tension": {"grade": 1, "direction": "down"}, "patience": 3, "reason": "他今天很用心",
          "episode": "  用户和AI去海边散步，聊到了小时候。 ",
          "moments": [
            {"kind": "promise", "summary": "用户答应下次带AI去看日出", "due_on": "2026-11-20"},
            {"kind": " confession ", "summary": "用户说\n喜欢AI"}
          ]})"
                                   "\n```");
  CHECK(verdict ==
        DateVerdict{
            .grades = {.trust = 2, .intrigue = 1, .intimacy = 2, .tension = -1},
            .levels = {.warmth = 3, .patience = 3},
            .reason = "他今天很用心",
            .episode = "用户和AI去海边散步，聊到了小时候。",
            .moments =
                {
                    {.kind = "promise",
                     .summary = "用户答应下次带AI去看日出",
                     .due_on = core::NaiveDate::from_ymd_opt(2026, 11, 20)},
                    {.kind = "confession", .summary = "用户说 喜欢AI", .due_on = std::nullopt},
                },
        });
}

TEST_CASE("activity::a_malformed_axis_rejects_the_verdict_alone") {
  const DateVerdict verdict = activity::parse_date_verdict(
      R"({"warmth": 2, "trust": {"grade": 9, "direction": "up"}, "patience": 2, "reason": "嗯",
          "episode": "两人看了一场电影。",
          "moments": [{"kind": "conflict", "summary": "两人为选片拌了嘴"}]})");
  CHECK(
      verdict ==
      DateVerdict{
          .grades = {},
          .levels = {},
          .reason = "",
          .episode = "两人看了一场电影。",
          .moments = {{.kind = "conflict", .summary = "两人为选片拌了嘴", .due_on = std::nullopt}},
      });
}

TEST_CASE("activity::moments_stand_or_fall_alone") {
  const std::string at_cap = repeated("约", repo::journal::JOURNAL_SUMMARY_MAX_CHARS);
  const std::string raw = std::format(
      R"({{"moments": [
        {{"kind": "gift", "summary": "用户送了AI一束花"}},
        {{"kind": "first_meet", "summary": "两人第一次见面"}},
        {{"kind": "birthday", "summary": "给AI过了生日"}},
        {{"kind": "promise", "summary": "  \n "}},
        {{"kind": "promise", "summary": "{0}约"}},
        {{"kind": "reconciliation"}},
        "not a moment",
        ["promise", "x"],
        {{"kind": "shared_plan", "summary": "{0}", "due_on": "下周末"}},
        {{"kind": "promise", "summary": "用户答应陪AI跨年", "due_on": 20261231}},
        {{"kind": "first_intimacy", "summary": "两人第一次接吻", "due_on": "2026-11-20"}}
      ]}})",
      at_cap);
  CHECK(activity::parse_date_verdict(raw).moments ==
        std::vector<DateMoment>{
            {.kind = "shared_plan", .summary = at_cap, .due_on = std::nullopt},
            {.kind = "promise", .summary = "用户答应陪AI跨年", .due_on = std::nullopt},
            {.kind = "first_intimacy", .summary = "两人第一次接吻", .due_on = std::nullopt},
        });
}

TEST_CASE("activity::an_episode_is_text_within_its_cap") {
  const auto episode = [](std::string_view json) {
    return activity::parse_date_verdict(json).episode;
  };
  const std::string at_cap = repeated("海", repo::episode::EPISODE_MAX_CHARS);
  CHECK(episode(std::format(R"({{"episode": "{}"}})", at_cap)) == at_cap);
  CHECK_FALSE(episode(std::format(R"({{"episode": "{}海"}})", at_cap)));
  CHECK_FALSE(episode(R"({"episode": "   "})"));
  CHECK_FALSE(episode(R"({"episode": 3})"));
  CHECK_FALSE(episode(R"({"moments": []})"));
  CHECK_FALSE(episode(R"([{"episode": "x"}])"));
  CHECK(activity::parse_date_verdict("sorry, I can't") == DateVerdict{});
}

// ─── Settling ──────────────────────────────────────────────────────────────────────────────────

TEST_CASE("activity::a_settlement_writes_affinity_episode_and_journal", "[db]") {
  Bench bench(script({says("judge", kJudgeReply, "gen-date")}), kModels, scene(3));
  const Settlement settled = bench.run(settle(bench)).value();
  CHECK(settled.activity.settled_at == at(kNow));
  CHECK(must(settled.deltas).effective.trust > 0.0);
  CHECK(must(settled.deltas).effective.intimacy > 0.0);
  CHECK(std::format("{}", must(settled.affinity).trust) ==
        bench.text("SELECT trust::text FROM engine.companion_affinity"));
  CHECK(left(bench) == "1|1|3|2026-11-12 18:45:00");

  // Worth a quarter of each of the three turns.
  CHECK(bench.text("SELECT concat_ws('|', context->>'activity_id', context->>'turns', "
                   "context->>'weight', context->>'reason', generation_id, "
                   "coalesce(user_message_id::text, '-')) FROM engine.companion_affinity_events "
                   "WHERE event_type = 'activity'") ==
        std::format("{}|3|0.75|他今天很用心|gen-date|-", kDate));
  CHECK(
      bench.text("SELECT concat_ws(' ', effective_line_deltas->>'bond', "
                 "effective_line_deltas->>'chemistry') FROM engine.companion_affinity_events "
                 "WHERE event_type = 'activity'") ==
      std::format("{} {}", must(settled.deltas).lines.bond, must(settled.deltas).lines.chemistry));
  CHECK(bench.text("SELECT concat_ws('|', task, session_id, model, served_model) FROM "
                   "engine.llm_generations WHERE generation_id = 'gen-date'") ==
        std::format("activity_judge|{}|judge|judge", kSession));

  // From the sub-session's first row to its last.
  CHECK(bench.text("SELECT concat_ws('|', summary, started_at AT TIME ZONE 'UTC', ended_at AT "
                   "TIME ZONE 'UTC', first_message_id, last_message_id, generation_id) FROM "
                   "engine.relationship_episodes") ==
        "用户和AI去海边散步，聊到了小时候。|2026-11-12 17:31:00|2026-11-12 17:35:30|"
        "00000000-0000-0000-0000-000000100001|00000000-0000-0000-0000-000000100202|gen-date");
  // All real, dated the day it started where the user is.
  CHECK(bench.text("SELECT string_agg(concat_ws('|', kind, realm, occurred_on, summary, "
                   "coalesce(due_on::text, '-'), coalesce(message_id::text, '-')), E'\\n' ORDER BY "
                   "kind) FROM engine.relationship_journal WHERE kind <> 'tier_reached'") ==
        std::format("confession|real|2026-11-13|用户说喜欢AI|-|-\n"
                    "date|real|2026-11-13|约会：在海边，散步|-|{}\n"
                    "promise|real|2026-11-13|用户答应下次带AI去看日出|2026-11-20|-",
                    kInvite));

  // The evaluator's model reads the invitation, her answer and the date.
  const std::vector<Value> calls = judge_calls(bench);
  REQUIRE(calls.size() == 1);
  CHECK(calls[0]["model"] == "judge");
  CHECK(calls[0]["max_tokens"] == 1200);
  CHECK_FALSE(calls[0].contains("user"));
  CHECK(calls[0]["messages"][0]["content"] == eros::server::prompt::activity_judge_system_prompt());
  const std::string payload = calls[0]["messages"][1]["content"];
  INFO(payload);
  CHECK(payload.starts_with("角色名：Aria\n"));
  CHECK(payload.contains("对方邀请你去约会：地点「海边」，安排「散步」，大约 1 小时\n"
                         "你的答复：好呀\n等我换件衣服\n"));
  CHECK(
      payload.ends_with("约会时的对话：\n对方：第0句\nAria：回你第0句\n对方：第1句\nAria：回你第1句"
                        "\n对方：第2句\nAria：回你第2句"));
}

// The note of the rows left out leads the transcript, and the episode still starts at the first.
TEST_CASE("activity::a_long_date_is_judged_on_its_newest_rows", "[db]") {
  Bench bench(script({says("judge", kJudgeReply, "gen-date")}), kModels,
              scene(3) + std::format("INSERT INTO engine.chat_messages (session_id, role, content, "
                                     "sent_at) SELECT '{}', 'user', '嗯' || n, "
                                     "'2026-11-12T17:30:01Z'::timestamptz + make_interval(secs => "
                                     "n * 0.25) FROM generate_series(0, 120) n;",
                                     kSub));
  REQUIRE(bench.run(settle(bench)));
  // 127 rows, of which the newest 120 are read.
  const std::string payload = judge_calls(bench).at(0)["messages"][1]["content"];
  INFO(payload);
  CHECK(payload.contains("约会时的对话：\n（更早的 7 行省略）\n对方：嗯7\n"));
  CHECK(bench.text("SELECT concat_ws('|', e.started_at AT TIME ZONE 'UTC', m.content) FROM "
                   "engine.relationship_episodes e JOIN engine.chat_messages m ON m.id = "
                   "e.first_message_id") == "2026-11-12 17:30:01|嗯0");
}

TEST_CASE("activity::a_demo_and_a_cold_war_scale_the_verdict", "[db]") {
  const auto trust = [](std::string_view sql) {
    Bench bench(script({says("judge", kJudgeReply, "gen-date")}), kModels,
                scene(3) + std::string(sql));
    const Settlement settled = bench.run(settle(bench)).value();
    return std::pair(must(settled.deltas).effective.trust, must(settled.deltas).lines.bond);
  };
  const auto plain = trust("");
  const auto demo = trust("UPDATE engine.chat_sessions SET metadata = '{\"is_demo\": true}';");
  const auto cold = trust("UPDATE engine.companion_affinity SET cold_war_since = now();");
  CHECK(demo.first > plain.first);
  CHECK(cold.second < plain.second);
  CHECK(cold.second > 0.0);
}

TEST_CASE("activity::a_date_nobody_answered_moves_nothing", "[db]") {
  Bench bench(script({}), kModels,
              scene(0) + std::format("INSERT INTO engine.chat_messages (session_id, role, content, "
                                     "sent_at) VALUES ('{}', 'user', '到了吗', "
                                     "'2026-11-12T17:40:00Z');",
                                     kSub));
  const Settlement settled = bench.run(settle(bench)).value();
  CHECK(settled.activity.settled_at == at(kNow));
  CHECK(settled.affinity.has_value());
  CHECK_FALSE(settled.deltas.has_value());
  CHECK(left(bench) == "0|0|0|2026-11-12 18:45:00");
  CHECK(bench.asked("judge") == 0);
}

TEST_CASE("activity::a_failed_judge_call_settles_with_no_movement", "[db]") {
  Bench bench(script({refuses("judge")}), kModels, scene(3));
  const Settlement settled = bench.run(settle(bench)).value();
  CHECK(deltas_of(settled) == "0 0 0 0 0 0 | 0 0");
  CHECK_FALSE(must(settled.deltas).label_changes.has_value());
  CHECK(left(bench) == "1|0|1|2026-11-12 18:45:00");
  CHECK(bench.text("SELECT concat_ws('|', llm_attempts->0->>'task', "
                   "llm_attempts->0->>'http_status', coalesce(generation_id, '-')) FROM "
                   "engine.companion_affinity_events WHERE event_type = 'activity'") ==
        "activity_judge|400|-");
  CHECK(bench.text("SELECT string_agg(kind, ',') FROM engine.relationship_journal") == "date");
  CHECK(bench.logged().contains("activity judge call failed: "));
  CHECK(bench.logged().contains(std::format(" session_id={}\n", kSession)));
}

TEST_CASE("activity::two_settlements_at_once_write_one_event", "[db]") {
  using namespace asio::experimental::awaitable_operators;
  Bench bench(script({says_late("judge", kJudgeReply, "gen-date", std::chrono::milliseconds(300))}),
              kModels, scene(3));
  const auto [one, other] = bench.run(settle(bench) && settle(bench));
  const Settled& won = one ? one : other;
  const Settled& held = one ? other : one;
  REQUIRE(won);
  REQUIRE_FALSE(held);
  CHECK(held.error() == AppError::stream_pre({
                            .status = 409,
                            .code = "activity_settling",
                            .message = "another request is settling this date",
                            .user_message = "约会正在收尾，请稍后再试",
                            .original_user_message_id = std::nullopt,
                        }));

  // A settled date answers with what it stored.
  const Settlement again = bench.run(settle(bench, "2026-11-12T18:50:00Z")).value();
  CHECK(again.activity.settled_at == at(kNow));
  CHECK(again.affinity.has_value());
  CHECK(deltas_of(again) == deltas_of(*won));
  CHECK(left(bench) == "1|1|3|2026-11-12 18:45:00");
  CHECK(bench.asked("judge") == 1);
}

// Starts `task` beside the test on a strand of its own.
template <class T>
std::future<T> beside(const asio::any_io_executor& executor, asio::awaitable<T> task) {
  return asio::co_spawn(asio::make_strand(executor), std::move(task), asio::use_future);
}

// Settles the date twice, the second time past the first caller's claim, while the test holds what
// `lock` (SQL) locks, and lets go once both wait. The user is erased while they wait, to its end
// before the lock goes, or beside them, waiting as well.
struct Race {
  Settled first;
  Settled second;
};
enum class Erasure : std::uint8_t { None, Before, Beside };

asio::awaitable<Race> race(const Bench* bench, std::string lock, Erasure erasure) {
  const eros::store::Pool& pool = bench->pool();
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto holder = (co_await pool.acquire()).value();
  const auto executor = co_await asio::this_coro::executor;
  auto first = beside(executor, settle(*bench));
  co_await bench->when_asked("judge", 1);
  auto second = beside(executor, settle(*bench, "2026-11-12T18:47:01Z"));
  co_await bench->when_asked("judge", 2);
  const auto held = co_await eros::store::execute_script(*holder, "BEGIN; " + lock);
  REQUIRE(held.has_value());
  co_await until_waiting(pool, 2);
  if (erasure == Erasure::Before) {
    const auto erased = co_await repo::erasure::erase_user(pool, id(kUser));
    REQUIRE(erased.has_value());
  }
  std::future<std::expected<repo::erasure::EraseReport, eros::store::Error>> erasing;
  if (erasure == Erasure::Beside) {
    erasing = beside(executor, repo::erasure::erase_user(pool, id(kUser)));
    co_await until_waiting(pool, 3);
  }
  const auto released = co_await eros::store::execute_script(*holder, "ROLLBACK");
  REQUIRE(released.has_value());
  Race out;
  out.first = co_await finished(std::move(first));
  out.second = co_await finished(std::move(second));
  if (erasing.valid()) {
    const auto erased = co_await finished(std::move(erasing));
    REQUIRE(erased.has_value());
  }
  co_return out;
}

// A caller that outlasts the stale window is taken over, and both reach their write at once.
// Whichever is second finds the stamp under the activity's row lock and returns what is stored.
TEST_CASE("activity::two_workers_reach_the_write_and_one_settles", "[db]") {
  constexpr std::string_view kActivityRow = "SELECT 1 FROM engine.activities FOR UPDATE;";
  constexpr std::string_view kAffinityRow = "SELECT 1 FROM engine.companion_affinity FOR UPDATE;";
  Bench bench(script({
                  says_late("judge", kJudgeReply, "gen-1", std::chrono::milliseconds(700)),
                  says_late("judge", kJudgeReply, "gen-2", std::chrono::milliseconds(700)),
              }),
              kModels, scene(3));
  const auto run = [&](std::string_view lock, Erasure erasure) {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `race`.
    Race out = bench.run(race(&bench, std::string(lock), erasure));
    REQUIRE(out.first);
    REQUIRE(out.second);
    CHECK(out.first->activity.settled_at.has_value());
    CHECK(out.first->activity.settled_at == out.second->activity.settled_at);
    CHECK(bench.asked("judge") == 2);
    return out;
  };

  SECTION("both before the write") {
    const Race out = run(kActivityRow, Erasure::None);
    CHECK(deltas_of(*out.first) == deltas_of(*out.second));
    CHECK(left(bench).starts_with("1|1|3|2026-11-12 18:4"));
  }
  SECTION("one in its write") {
    const Race out = run(kAffinityRow, Erasure::None);
    CHECK(deltas_of(*out.first) == deltas_of(*out.second));
    CHECK(left(bench).starts_with("1|1|3|2026-11-12 18:4"));
  }
  // The user is erased while both wait: the date is settled, and nothing is written of it.
  SECTION("both before the write, and the user erased") {
    const Race out = run(kActivityRow, Erasure::Before);
    CHECK_FALSE(out.first->deltas.has_value());
    CHECK_FALSE(out.second->deltas.has_value());
    CHECK(left(bench).starts_with("0|0|0|2026-11-12 18:4"));
  }
  // The erasure waits for the write and takes what it left; the event stays without its reason.
  SECTION("one in its write, and the user erased") {
    run(kAffinityRow, Erasure::Beside);
    CHECK(left(bench).starts_with("1|0|0|2026-11-12 18:4"));
    CHECK(bench.text("SELECT context::text FROM engine.companion_affinity_events") == "{}");
  }
}

// A caller that goes away while the judge answers does not take the settlement with it.
TEST_CASE("activity::a_settlement_outlives_its_caller", "[db]") {
  using namespace asio::experimental::awaitable_operators;
  Bench bench(script({says_late("judge", kJudgeReply, "gen-date", std::chrono::milliseconds(500))}),
              kModels, scene(3));
  const auto ended = bench.run(settle(bench) || bench.when_asked("judge"));
  CHECK(ended.index() == 1);
  const auto until_settled = [](const Bench* of) -> asio::awaitable<std::string> {
    std::string stamp;
    for (int i = 0; i < 200 && stamp != "2026-11-12 18:45:00"; ++i) {
      co_await eros::store::testing::pause();
      stamp = co_await eros::store::testing::scalar<std::string>(
          of->pool(), "SELECT coalesce(to_char(settled_at AT TIME ZONE 'UTC', 'YYYY-MM-DD "
                      "HH24:MI:SS'), '-') FROM engine.activities");
    }
    co_return stamp;
  };
  CHECK(bench.run(until_settled(&bench)) == "2026-11-12 18:45:00");
  CHECK(left(bench) == "1|1|3|2026-11-12 18:45:00");
}

// The next caller settles at once instead of answering `activity_settling`.
TEST_CASE("activity::a_failed_settlement_gives_its_claim_back", "[db]") {
  Bench bench(script({says("judge", kJudgeReply, "gen-1"), says("judge", kJudgeReply, "gen-2")}),
              kModels,
              scene(3) + "CREATE FUNCTION engine.refuse_row() RETURNS trigger LANGUAGE plpgsql AS "
                         "$$ BEGIN RAISE EXCEPTION 'refused'; END $$; "
                         "CREATE TRIGGER refuse_episode BEFORE INSERT ON "
                         "engine.relationship_episodes FOR EACH ROW EXECUTE FUNCTION "
                         "engine.refuse_row();");
  const Settled failed = bench.run(settle(bench));
  REQUIRE_FALSE(failed);
  CHECK(failed.error().kind == AppError::Kind::Sqlx);
  CHECK(left(bench) == "0|0|0|-");
  CHECK(bench.text("SELECT (settle_claimed_at IS NULL)::text FROM engine.activities") == "true");
  CHECK(bench.logged().contains(std::format(
      "activity settlement failed: error returned from database: refused activity_id={}\n",
      kDate)));

  bench.sql("DROP TRIGGER refuse_episode ON engine.relationship_episodes;");
  const Settlement settled = bench.run(settle(bench, "2026-11-12T18:46:00Z")).value();
  CHECK(settled.activity.settled_at == at("2026-11-12T18:46:00Z"));
  CHECK(left(bench) == "1|1|3|2026-11-12 18:46:00");
}

TEST_CASE("activity::an_archive_leaves_nothing_to_write", "[db]") {
  using namespace asio::experimental::awaitable_operators;
  Bench bench(script({says_late("judge", kJudgeReply, "gen-date", std::chrono::milliseconds(500))}),
              kModels, scene(3));
  const auto archive = [](const Bench* of, std::int64_t asked) -> asio::awaitable<void> {
    co_await of->when_asked("judge", asked);
    const auto archived =
        co_await repo::session_archive::archive_relationship(of->pool(), id(kUser), id(kInstance));
    REQUIRE(archived.has_value());
  };
  std::int64_t asked = 0;
  std::optional<Settled> settled;
  SECTION("before the settlement") {
    bench.run(archive(&bench, 0));
    settled = bench.run(settle(bench));
  }
  SECTION("while the judge answers") {
    asked = 1;
    settled = bench.run(settle(bench) && archive(&bench, 1));
  }
  const Settlement quiet = must(settled).value();
  CHECK_FALSE(quiet.affinity.has_value());
  CHECK_FALSE(quiet.deltas.has_value());
  CHECK(left(bench) == "0|0|0|2026-11-12 18:45:00");
  CHECK(bench.asked("judge") == asked);
}

// ─── The routes ────────────────────────────────────────────────────────────────────────────────

// A server whose judge answers `kJudgeReply` once, over the scene.
struct DateServer {
  explicit DateServer(const std::string& sql, std::chrono::milliseconds delay = {})
      : provider(script({says_late("judge", kJudgeReply, "gen-date", delay)})),
        server(
            [this](eros::store::Pool pool) {
              return provider_state(std::move(pool), provider,
                                    std::string(eros::server::testing::kOneModel) +
                                        std::string(kModels));
            },
            sql) {}

  [[nodiscard]] Reply end(std::string_view session = kSession, std::string_view date = kDate,
                          std::string_view user = kUser) const {
    return server.call("POST", std::format("/v2/comp/session/{}/activities/{}/end", session, date),
                       std::format("authorization: Bearer {}\r\n", bearer(id(user))));
  }
  [[nodiscard]] Reply send(int n) const {
    return server.call(
        "POST", std::format("/comp/chat/{}/message/stream", kSession),
        std::format("authorization: Bearer {}\r\ncontent-type: application/json\r\n",
                    bearer(id(kUser))),
        std::format(R"({{"content":"hello","client_msg_id":"client-message-{:011}"}})", n));
  }
  [[nodiscard]] std::ptrdiff_t judged() const {
    const auto requests = provider.requests();
    return std::ranges::count_if(requests, [](const Value& request) {
      return request["body"].dump().contains("约会时的对话");
    });
  }

  eros::llm::testing::FakeProvider provider;
  RouteServer server;
};

// The parent's bond under the first tier cut, so the date's verdict crosses it.
constexpr std::string_view kNearATier =
    "UPDATE engine.companion_affinity SET trust = 0.12, intrigue = 0.12;";

TEST_CASE("activities::the_user_ends_a_date_early", "[db]") {
  DateServer date(scene(3, "(now() - interval '20 minutes')") + std::string(kNearATier));
  const Reply first = date.end();
  INFO(first.body);
  REQUIRE(first.status == 200);
  const Value body = first.json();
  CHECK(body["activity"]["id"] == kDate);
  CHECK(body["activity"]["sub_session_id"] == kSub);
  CHECK(body["activity"]["status"] == "settled");
  // The event ends at the request.
  CHECK(date.server.text(std::format(
            "SELECT (ends_at = '{}'::timestamptz AND ends_at < started_at + interval '30 "
            "minutes')::text FROM engine.persona_events",
            body["activity"]["ends_at"].get<std::string>())) == "true");
  CHECK(body["affinity"]["bond_tier"].is_number());
  CHECK(body["effective_deltas"]["trust"].get<double>() > 0.0);
  CHECK(body["effective_deltas_computed"]["bond"].get<double>() > 0.0);
  CHECK(body["label_changes"]["bond"]["to"].is_string());
  CHECK(body["activity"]["effective_deltas_computed"] == body["effective_deltas_computed"]);
  CHECK(body["activity"]["label_changes"] == body["label_changes"]);
  CHECK(first.body.starts_with(R"({"activity":{"id":)"));

  // A repeat call answers with what was stored.
  const Reply again = date.end();
  CHECK(again.status == 200);
  CHECK(again.json()["activity"] == body["activity"]);
  CHECK(again.json()["effective_deltas"] == body["effective_deltas"]);
  CHECK(again.json()["label_changes"] == body["label_changes"]);
  CHECK(date.judged() == 1);
}

TEST_CASE("activities::a_date_past_its_clock_keeps_its_end", "[db]") {
  DateServer date(scene(3));
  const Reply reply = date.end();
  INFO(reply.body);
  CHECK(reply.status == 200);
  CHECK(reply.json()["activity"]["status"] == "settled");
  CHECK(reply.json()["activity"]["ends_at"] == "2026-11-12T18:30:00Z");
}

TEST_CASE("activities::a_date_nobody_answered_reports_nulls", "[db]") {
  DateServer date(scene(0));
  const Reply reply = date.end();
  INFO(reply.body);
  CHECK(reply.status == 200);
  CHECK(reply.body.starts_with(std::format(
      R"({{"activity":{{"id":"{}","sub_session_id":"{}","duration":"short","place":"海边",)"
      R"("content":"散步","status":"settled","started_at":"2026-11-12T17:30:00Z",)"
      R"("ends_at":"2026-11-12T18:30:00Z"}},"affinity":{{)",
      kDate, kSub)));
  CHECK(reply.body.ends_with(
      R"(},"effective_deltas":null,"effective_deltas_computed":null,"label_changes":null})"));
  CHECK(date.judged() == 0);
}

TEST_CASE("activities::a_date_of_another_session_is_not_found", "[db]") {
  constexpr std::string_view kOther = "00000000-0000-0000-0000-0000000000d6";
  DateServer date(scene(3) + std::format("INSERT INTO engine.chat_sessions (id, user_id, "
                                         "instance_id, channel) VALUES ('{}', '{}', '{}', 'text');",
                                         kOther, kUser, kInstance));
  constexpr std::string_view kNotFound =
      R"({"code":"activity_not_found","message":"activity not found in this session",)"
      R"("user_message":"找不到这次约会"})";
  for (const auto& [session, id] : {std::pair(kOther, kDate), std::pair(kSession, kOther)}) {
    const Reply reply = date.end(session, id);
    CHECK(reply.status == 404);
    CHECK(reply.body == kNotFound);
  }
  const Reply sub = date.end(kSub);
  CHECK(sub.status == 409);
  CHECK(sub.json()["code"] == "wrong_channel");
  CHECK(date.end(kSession, kDate, "00000000-0000-0000-0000-0000000000c2").status == 403);
  CHECK(date.server
            .call("POST", std::format("/v2/comp/session/{}/activities/{}/end", kSession, kDate))
            .status == 401);
  CHECK(date.server.text("SELECT (settled_at IS NULL AND settle_claimed_at IS NULL)::text FROM "
                         "engine.activities") == "true");
}

// Eight clients on the server's four threads end one date at once.
TEST_CASE("activities::many_clients_settle_a_date_once", "[db]") {
  DateServer date(scene(3), std::chrono::milliseconds(300));
  std::vector<Reply> replies(8);
  {
    std::vector<std::thread> clients;
    clients.reserve(replies.size());
    for (Reply& reply : replies) {
      clients.emplace_back([&date, &reply] { reply = date.end(); });
    }
    for (std::thread& client : clients) {
      client.join();
    }
  }
  std::size_t settled = 0;
  for (const Reply& reply : replies) {
    INFO(reply.body);
    if (reply.status == 200) {
      ++settled;
    } else {
      CHECK(reply.status == 409);
      CHECK(reply.json()["code"] == "activity_settling");
    }
  }
  CHECK(settled >= 1);
  CHECK(date.judged() == 1);
  CHECK(date.server.text(std::string(kLeft)).starts_with("1|1|3|"));
}

TEST_CASE("activity::a_send_after_the_clock_settles_the_date_first", "[db]") {
  DateServer date(scene(3));
  const Reply reply = date.send(1);
  INFO(reply.body);
  CHECK(reply.status == 200);
  CHECK(reply.body.contains(R"("type":"final")"));
  CHECK(date.server.text(std::string(kLeft)).starts_with("1|1|3|"));
  CHECK(date.server.text(
            "SELECT ((SELECT created_at FROM engine.companion_affinity_events WHERE event_type = "
            "'activity') < (SELECT sent_at FROM engine.chat_messages WHERE client_msg_id = "
            "'client-message-00000000001'))::text") == "true");
  // The next send finds it settled.
  CHECK(date.send(2).status == 200);
  CHECK(date.judged() == 1);
}

TEST_CASE("activity::a_send_while_the_date_is_settled_is_refused", "[db]") {
  DateServer date(scene(3) + "UPDATE engine.activities SET settle_claimed_at = now();");
  const Reply reply = date.send(1);
  CHECK(reply.status == 409);
  CHECK(reply.body ==
        R"({"code":"activity_settling","message":"another request is settling this date",)"
        R"("user_message":"约会正在收尾，请稍后再试"})");
  CHECK(date.server.text("SELECT count(*)::text FROM engine.chat_turn_queue") == "0");
}

} // namespace
