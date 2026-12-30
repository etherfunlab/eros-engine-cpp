// SPDX-License-Identifier: MIT
// The profile rebuild: the ledger as the model reads it, what each answer does to the profile, and
// what becomes of a rebuild whose claim is lost while the model is answering.
#include "config/env.hpp"
#include "pipeline/profile_rebuild.hpp"
#include "support/background.hpp"
#include "support/fake_provider.hpp"
#include "support/pipeline_test.hpp"
#include "support/repo_test.hpp"

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/erasure.hpp"
#include "eros/store/repo/human_fact.hpp"
#include "eros/store/repo/profile_state.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace profile_state = eros::store::repo::profile_state;
namespace rebuilds = eros::server::pipeline::profile_rebuild;
using eros::core::char_count;
using eros::core::Uuid;
using eros::core::Value;
using eros::server::testing::answers;
using eros::server::testing::Bench;
using eros::server::testing::completion;
using eros::server::testing::refuses;
using eros::server::testing::says;
using eros::server::testing::says_late;
using eros::server::testing::script;
using eros::store::repo::human_fact::HumanFactRow;
using eros::store::testing::id;
using eros::store::testing::must;
using profile_state::ClaimToken;
using rebuilds::RebuildOutcome;
using rebuilds::RebuildTally;
using rebuilds::render_ledger;

constexpr std::string_view kUser = "00000000-0000-0000-0000-0000000000c1";
constexpr std::string_view kOther = "00000000-0000-0000-0000-0000000000c2";
constexpr std::string_view kModel = "fake/profile";
constexpr std::string_view kModels = R"(
[tasks.insight_extraction]
model = "fake/facts"
filter_prompt = "p"
[tasks.profile_rebuild]
model = "fake/profile"
)";
constexpr std::size_t kNoLimit = std::numeric_limits<std::size_t>::max();

HumanFactRow fact(std::string_view content, std::string_view domain, std::int32_t occurrences,
                  std::string_view last_seen, std::string_view persistence = "unknown") {
  HumanFactRow row{};
  row.content = content;
  row.domain = domain;
  row.evidence_type = "explicit_statement";
  row.persistence = persistence;
  row.occurrences = occurrences;
  row.session_count = occurrences > 1 ? 2 : 1;
  row.last_seen_at = eros::store::testing::at(last_seen);
  return row;
}

// A fact in the ledger of `user`.
std::string ledger(std::string_view user, std::string_view content, std::string_view domain,
                   std::string_view evidence = "explicit_statement",
                   std::string_view persistence = "stable", int occurrences = 1, int sessions = 1) {
  return std::format("INSERT INTO engine.human_facts (user_id, content, category, domain, "
                     "evidence_type, temporality, persistence, confidence, occurrences, "
                     "session_count, first_seen_at, last_seen_at) VALUES ('{}', '{}', 'other', "
                     "'{}', '{}', 'current', '{}', 'high', {}, {}, now(), now());",
                     user, content, domain, evidence, persistence, occurrences, sessions);
}

// A profile of a day ago.
std::string profile(std::string_view user) {
  return std::format("INSERT INTO engine.human_insights (user_id, occupation, interests, "
                     "updated_at) VALUES ('{}', '后端工程师', ARRAY['爬山'], now() - interval '1 "
                     "day');",
                     user);
}

std::string pending(std::string_view user, int facts = 1, int failures = 0, bool due = false) {
  return std::format("INSERT INTO engine.human_profile_state (user_id, pending_facts, "
                     "last_fact_at, rebuild_failures, rebuild_due) VALUES ('{}', {}, now() - "
                     "interval '2 hours', {}, {});",
                     user, facts, failures, due);
}

ClaimToken claim(Bench& bench, std::string_view user) {
  const auto token =
      bench.run(profile_state::claim(bench.pool(), id(user), std::chrono::seconds(600)));
  REQUIRE(token.has_value());
  return must(*token);
}

RebuildOutcome rebuild(Bench& bench, std::string_view user) {
  return bench.run(rebuilds::rebuild_user(bench.state(), id(user), claim(bench, user)));
}

// Occupation, interests, mental health, kinks, and whether they were written just now.
std::string profile_of(Bench& bench, std::string_view user) {
  return bench.text(std::format(
      "SELECT COALESCE((SELECT concat_ws('|', COALESCE(occupation, '-'), interests::text, "
      "COALESCE(mental_health, '-'), kinks::text, updated_at > now() - interval '1 minute') FROM "
      "engine.human_insights WHERE user_id = '{}'), 'none')",
      user));
}

// Pending facts, failures, whether it was ever rebuilt, and whether it is claimed.
std::string state_of(Bench& bench, std::string_view user) {
  return bench.text(std::format(
      "SELECT COALESCE((SELECT concat_ws('|', pending_facts, rebuild_failures, last_rebuilt_at IS "
      "NOT NULL, claimed_at IS NOT NULL) FROM engine.human_profile_state WHERE user_id = '{}'), "
      "'none')",
      user));
}

std::string events(Bench& bench) {
  return bench.text("SELECT COALESCE(string_agg(concat_ws('|', stage, status, payload::text, "
                    "session_id, message_id), E'\\n'), '') FROM engine.human_insights_events");
}

} // namespace

TEST_CASE("profile_rebuild::ledger_text") {
  const std::vector<HumanFactRow> rows{
      fact("A", "career", 1, "2026-10-20T08:30:00Z"),
      fact("B", "hobby", 3, "2026-10-05T08:30:00Z"),
      fact("C", "career", 3, "2026-10-10T08:30:00Z", "stable"),
  };
  // By occurrences, then recency; a group stands where its first fact came.
  const std::string whole =
      "## career\n"
      "- C（证据: explicit_statement；持续性: stable；复现: repeated_across_sessions，×3，2 "
      "个会话；最近 2026-10-10）\n"
      "- A（证据: explicit_statement；复现: once；最近 2026-10-20）\n"
      "## hobby\n"
      "- B（证据: explicit_statement；复现: repeated_across_sessions，×3，2 个会话；最近 "
      "2026-10-05）";
  CHECK(render_ledger(rows, kNoLimit) == whole);
  CHECK(render_ledger(rows, char_count(whole)) == whole);
  CHECK(render_ledger({}, rebuilds::LEDGER_BUDGET_CHARS).empty());
  HumanFactRow in_session = fact("在煮面", "lifestyle", 2, "2026-10-22T23:59:59Z", "transient");
  in_session.session_count = 1;
  CHECK(render_ledger(std::vector{in_session}, kNoLimit) ==
        "## lifestyle\n- 在煮面（证据: explicit_statement；持续性: transient；复现: "
        "repeated_in_session，×2，1 个会话；最近 2026-10-22）");
}

TEST_CASE("profile_rebuild::the_first_fact_over_the_budget_ends_the_ledger") {
  const std::vector<HumanFactRow> rows{
      fact("one", "career", 3, "2026-10-20T08:30:00Z"),
      fact("a much longer second fact", "hobby", 2, "2026-10-20T08:30:00Z"),
      fact("3", "career", 1, "2026-10-20T08:30:00Z"),
  };
  const std::string two = render_ledger(std::span(rows).first(2), kNoLimit);
  CHECK(render_ledger(rows, char_count(two)) == two);
  // One character less: the second goes with its header, and the third, which would fit, does not
  // take its place.
  const std::string one = render_ledger(std::span(rows).first(1), kNoLimit);
  CHECK(render_ledger(rows, char_count(two) - 1) == one);
  CHECK(render_ledger(rows, char_count(one) - 1).empty());
}

TEST_CASE("profile_rebuild::answers", "[db]") {
  struct Case {
    std::string answer;
    std::string finish_reason;
    RebuildOutcome outcome;
    std::string event;
    std::string profile;
  };
  const std::string written = "编辑|{}|-|{}|t";
  const std::string cleared = "-|{}|-|{}|t";
  const std::string kept = "后端工程师|{爬山}|-|{}|f";
  const std::vector<Case> cases{
      {
          .answer = R"({"occupation":"编辑"})",
          .finish_reason = "stop",
          .outcome = RebuildOutcome::Ok,
          .event = R"(profile|ok|{"occupation": "编辑"})",
          .profile = written,
      },
      {
          .answer = "```json\n{\"occupation\":\"编辑\"}\n```",
          .finish_reason = "",
          .outcome = RebuildOutcome::Ok,
          .event = R"(profile|ok|{"occupation": "编辑"})",
          .profile = written,
      },
      {
          .answer = "整理如下 {\"occupation\":\"编辑\"} 完毕",
          .finish_reason = "",
          .outcome = RebuildOutcome::Ok,
          .event = R"(profile|ok|{"occupation": "编辑"})",
          .profile = written,
      },
      // The row holds what the model wrote, the profile what is of the right type.
      {
          .answer = R"({"occupation":"编辑","interests":"爬山","mental_health":"焦虑"})",
          .finish_reason = "",
          .outcome = RebuildOutcome::Ok,
          .event =
              R"(profile|ok|{"interests": "爬山", "occupation": "编辑", "mental_health": "焦虑"})",
          .profile = written,
      },
      {
          .answer = "{}",
          .finish_reason = "",
          .outcome = RebuildOutcome::Empty,
          .event = "profile|empty|{}",
          .profile = cleared,
      },
      {
          .answer = R"({"occupation":5})",
          .finish_reason = "",
          .outcome = RebuildOutcome::Empty,
          .event = R"(profile|empty|{"occupation": 5})",
          .profile = cleared,
      },
      {
          .answer = R"([{"occupation":"编辑"}])",
          .finish_reason = "",
          .outcome = RebuildOutcome::Failed,
          .event = R"(profile|parse_error|{"raw": "[{\"occupation\":\"编辑\"}]"})",
          .profile = kept,
      },
      {
          .answer = R"({"interests":["爬)",
          .finish_reason = "length",
          .outcome = RebuildOutcome::Failed,
          .event =
              R"(profile|parse_error|{"raw": "{\"interests\":[\"爬", "finish_reason": "length"})",
          .profile = kept,
      },
      {
          .answer = "抱歉",
          .finish_reason = "",
          .outcome = RebuildOutcome::Failed,
          .event = R"(profile|parse_error|{"raw": "抱歉"})",
          .profile = kept,
      },
  };
  std::vector<Value> rules;
  for (const Case& one : cases) {
    Value respond = Value::object();
    respond["body"] =
        completion(kModel, one.answer, std::format("gen-{}", rules.size()), one.finish_reason);
    rules.push_back(answers(kModel, std::move(respond)));
  }
  Bench bench(script(rules), kModels, ledger(kUser, "是后端工程师", "career"));
  for (const Case& one : cases) {
    INFO(one.answer);
    bench.sql("TRUNCATE engine.human_insights, engine.human_insights_events, "
              "engine.human_profile_state;" +
              profile(kUser) + pending(kUser));
    CHECK(rebuild(bench, kUser) == one.outcome);
    CHECK(events(bench) == one.event);
    CHECK(profile_of(bench, kUser) == one.profile);
    CHECK(state_of(bench, kUser) ==
          (one.outcome == RebuildOutcome::Failed ? "1|1|f|f" : "0|0|t|f"));
  }
  const Value body = bench.provider().requests().at(0)["body"];
  CHECK(body["user"] == "11111111-1111-1111-1111-111111111114");
  REQUIRE(body["messages"].size() == 1);
  CHECK(body["messages"][0]["role"] == "user");
  CHECK(body["messages"][0]["content"].get<std::string>().contains("## career\n- 是后端工程师（"));
}

TEST_CASE("profile_rebuild::a_ledger_without_a_lasting_fact_is_not_asked_about", "[db]") {
  Bench bench(script({says(kModel, "{}", "gen-1")}), kModels,
              profile(kUser) + pending(kUser) + pending(kOther));
  // No facts at all; a user without a profile gets none.
  CHECK(rebuild(bench, kUser) == RebuildOutcome::Empty);
  CHECK(profile_of(bench, kUser) == "-|{}|-|{}|t");
  CHECK(state_of(bench, kUser) == "0|0|t|f");
  CHECK(rebuild(bench, kOther) == RebuildOutcome::Empty);
  CHECK(profile_of(bench, kOther) == "none");

  const std::string again = "UPDATE engine.human_profile_state SET pending_facts = 1;";
  bench.sql(again + ledger(kUser, "在煮面", "lifestyle", "observed_behavior", "transient", 4, 1));
  CHECK(rebuild(bench, kUser) == RebuildOutcome::Empty);
  CHECK(bench.asked(kModel) == 0);
  CHECK(events(bench).empty());
  // One that came back in another session is.
  bench.sql(again + "UPDATE engine.human_facts SET session_count = 2;");
  CHECK(rebuild(bench, kUser) == RebuildOutcome::Empty);
  CHECK(bench.asked(kModel) == 1);
}

TEST_CASE("profile_rebuild::the_ledger_bounds_the_profile", "[db]") {
  const std::string answer = R"({"occupation":"医生","kinks":["扮演医生"],"mental_health":"焦虑"})";
  Bench bench(script({says(kModel, answer, "gen-1", 2)}), kModels,
              ledger(kUser, "喜欢扮演医生", "kink", "roleplay_expression", "one_off") +
                  ledger(kOther, "长期失眠", "health") + pending(kUser) + pending(kOther));
  CHECK(rebuild(bench, kUser) == RebuildOutcome::Ok);
  CHECK(profile_of(bench, kUser) == "-|{}|-|{扮演医生}|t");
  CHECK(rebuild(bench, kOther) == RebuildOutcome::Ok);
  CHECK(profile_of(bench, kOther) == "医生|{}|焦虑|{扮演医生}|t");
}

TEST_CASE("profile_rebuild::the_last_failure_clears_a_profile_a_deletion_left", "[db]") {
  Bench bench(script({refuses(kModel)}), kModels,
              ledger(kUser, "是后端工程师", "career") + ledger(kOther, "是后端工程师", "career") +
                  profile(kUser) + profile(kOther) + pending(kUser, 1, 1, true) +
                  pending(kOther, 1, 2, false));
  CHECK(rebuild(bench, kUser) == RebuildOutcome::Failed);
  CHECK(profile_of(bench, kUser) == "后端工程师|{爬山}|-|{}|f");
  CHECK(state_of(bench, kUser) == "1|2|f|f");
  CHECK(rebuild(bench, kUser) == RebuildOutcome::Failed);
  CHECK(profile_of(bench, kUser) == "-|{}|-|{}|t");
  CHECK(state_of(bench, kUser) == "0|0|f|f");
  // A rebuild owed to new facts alone keeps the profile.
  CHECK(rebuild(bench, kOther) == RebuildOutcome::Failed);
  CHECK(profile_of(bench, kOther) == "后端工程师|{爬山}|-|{}|f");
  CHECK(state_of(bench, kOther) == "0|0|f|f");
  CHECK(events(bench).empty());
  CHECK(bench.logged().contains(
      "WARN eros_engine_cpp::pipeline::profile_rebuild: profile rebuild: LLM call failed: "));
}

// The claim goes while the model is answering: the rebuild writes and settles nothing, whoever
// holds the user now.
TEST_CASE("profile_rebuild::a_claim_lost_during_the_call", "[db]") {
  using namespace asio::experimental::awaitable_operators;
  constexpr std::string_view kGone = "profile rebuild: claim gone before the write, profile not "
                                     "written user_id=";
  const auto rules = [](std::string_view answer) {
    return script({says_late(kModel, answer, "gen-1", std::chrono::milliseconds(700))});
  };
  const std::string seed =
      ledger(kUser, "是后端工程师", "career") + profile(kUser) + pending(kUser);
  const std::string kept = "后端工程师|{爬山}|-|{}|f";
  // Released, as a deleted fact releases it, and taken by another worker.
  const std::string taken = "UPDATE engine.human_profile_state SET pending_facts = 2, claimed_at = "
                            "clock_timestamp();";

  SECTION("taken over") {
    Bench bench(rules(R"({"occupation":"编辑"})"), kModels, seed);
    const ClaimToken token = claim(bench, kUser);
    const RebuildOutcome outcome =
        bench.run(rebuilds::rebuild_user(bench.state(), id(kUser), token) &&
                  bench.meanwhile(std::string(kModel), taken));
    CHECK(outcome == RebuildOutcome::Empty);
    CHECK(profile_of(bench, kUser) == kept);
    CHECK(state_of(bench, kUser) == "2|0|f|t");
    CHECK(events(bench).empty());
    CHECK(bench.logged().contains(kGone));
  }
  SECTION("taken over, and the answer gives no profile") {
    Bench bench(rules("{}"), kModels, seed);
    const ClaimToken token = claim(bench, kUser);
    CHECK(bench.run(rebuilds::rebuild_user(bench.state(), id(kUser), token) &&
                    bench.meanwhile(std::string(kModel), taken)) == RebuildOutcome::Empty);
    CHECK(profile_of(bench, kUser) == kept);
    CHECK(state_of(bench, kUser) == "2|0|f|t");
    CHECK(events(bench) == "profile|empty|{}");
  }
  SECTION("taken over, and the answer does not read") {
    Bench bench(rules("抱歉"), kModels, seed);
    const ClaimToken token = claim(bench, kUser);
    CHECK(bench.run(rebuilds::rebuild_user(bench.state(), id(kUser), token) &&
                    bench.meanwhile(std::string(kModel), taken)) == RebuildOutcome::Failed);
    CHECK(profile_of(bench, kUser) == kept);
    CHECK(state_of(bench, kUser) == "2|0|f|t");
  }
  SECTION("the user erased") {
    Bench bench(rules(R"({"occupation":"编辑"})"), kModels, seed);
    const ClaimToken token = claim(bench, kUser);
    const auto erase = [](const Bench* of) -> asio::awaitable<void> {
      // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
      // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
      co_await of->when_asked(std::string(kModel));
      const auto report = co_await eros::store::repo::erasure::erase_user(of->pool(), id(kUser));
      if (!report) {
        throw std::runtime_error("the erasure failed");
      }
    };
    CHECK(bench.run(rebuilds::rebuild_user(bench.state(), id(kUser), token) && erase(&bench)) ==
          RebuildOutcome::Empty);
    CHECK(profile_of(bench, kUser) == "none");
    CHECK(state_of(bench, kUser) == "none");
    CHECK(events(bench).empty());
  }
}

TEST_CASE("profile_rebuild::no_connection_is_held_during_the_call", "[db]") {
  using namespace asio::experimental::awaitable_operators;
  Bench bench(
      script({
          says_late(kModel, R"({"occupation":"编辑"})", "gen-1", std::chrono::milliseconds(500)),
      }),
      kModels, ledger(kUser, "是后端工程师", "career") + pending(kUser));
  const ClaimToken token = claim(bench, kUser);
  bool all_idle = false;
  const auto look = [](const Bench* of, bool* idle) -> asio::awaitable<void> {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await of->when_asked(std::string(kModel));
    *idle = of->pool().size() > 0 && of->pool().num_idle() == of->pool().size();
  };
  CHECK(bench.run(rebuilds::rebuild_user(bench.state(), id(kUser), token) &&
                  look(&bench, &all_idle)) == RebuildOutcome::Ok);
  CHECK(all_idle);
}

TEST_CASE("profile_rebuild::a_batch_leaves_out_users_whose_claim_is_gone", "[db]") {
  Bench bench(script({says(kModel, R"({"occupation":"编辑"})", "gen-1")}), kModels,
              ledger(kUser, "是后端工程师", "career") + ledger(kOther, "是后端工程师", "career") +
                  pending(kUser) + pending(kOther));
  const std::vector<std::tuple<Uuid, ClaimToken>> claimed{
      {id(kOther), claim(bench, kOther)},
      {id(kUser), claim(bench, kUser)},
  };
  bench.sql(std::format("UPDATE engine.human_profile_state SET claimed_at = NULL WHERE user_id = "
                        "'{}';",
                        kOther));
  CHECK(bench.run(rebuilds::rebuild_claimed(bench.state(), claimed)) ==
        RebuildTally{.ok = 1, .empty = 0, .failed = 0, .skipped = 1});
  CHECK(bench.asked(kModel) == 1);
  CHECK(profile_of(bench, kOther) == "none");
  CHECK(profile_of(bench, kUser) == "编辑|{}|-|{}|t");
}

// Two servers sweep at once: each due user is rebuilt by one of them.
TEST_CASE("profile_rebuild::two_sweepers_share_the_users", "[db]") {
  using namespace asio::experimental::awaitable_operators;
  std::string seed;
  for (int i = 0; i < 8; ++i) {
    const std::string user = std::format("00000000-0000-0000-0000-0000000001{:02}", i);
    seed += ledger(user, "是后端工程师", "career") + pending(user);
  }
  // One user is not due: its last fact is recent.
  seed += pending(kUser) +
          "UPDATE engine.human_profile_state SET last_fact_at = now() WHERE "
          "user_id = '" +
          std::string(kUser) + "';";
  eros::server::config::Env env;
  env.profile_rebuild.batch = 3;
  env.profile_rebuild.tick = std::chrono::seconds(1);
  Bench bench(script({says(kModel, R"({"occupation":"编辑"})", "gen-1", 100)}), kModels, seed, env);
  const auto done = [](eros::store::Pool pool) -> asio::awaitable<void> {
    for (int i = 0; i < 1000; ++i) {
      const auto left = co_await eros::store::testing::scalar<std::int64_t>(
          pool, "SELECT count(*) FROM engine.human_profile_state WHERE pending_facts > 0");
      if (left == 1) {
        co_return;
      }
      co_await eros::store::testing::pause();
    }
    throw std::runtime_error("the sweepers did not finish");
  };
  bench.run(rebuilds::sweeper(bench.state()) || rebuilds::sweeper(bench.state()) ||
            done(bench.pool()));
  CHECK(bench.asked(kModel) == 8);
  CHECK(bench.text("SELECT count(*)::text FROM engine.human_insights") == "8");
  CHECK(state_of(bench, kUser) == "1|0|f|f");
  CHECK(bench.logged().contains(" INFO eros_engine_cpp::pipeline::profile_rebuild: profile rebuild "
                                "sweeper starting tick=1s idle=3600s claim_stale=600s batch=3\n"));
  CHECK(bench.logged().contains("profile rebuild: users swept ok=3 empty=0 failed=0 skipped=0\n"));
}
