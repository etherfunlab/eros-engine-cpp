// SPDX-License-Identifier: MIT
// The three insight chains of a turn: how each reads an answer that is nearly right, what it
// leaves in the database, and what an archive or another turn does to one that is waiting.
#include "app_state.hpp"
#include "pipeline/insights.hpp"
#include "support/fake_provider.hpp"
#include "support/pipeline_test.hpp"
#include "support/repo_test.hpp"

#include "eros/core/json.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace pipeline = eros::server::pipeline;
using eros::core::Value;
using eros::server::testing::Bench;
using eros::server::testing::refuses;
using eros::server::testing::says;
using eros::server::testing::says_late;
using eros::server::testing::script;
using eros::store::testing::id;
using pipeline::InsightTurn;

constexpr std::string_view kSession = "00000000-0000-0000-0000-0000000000d1";
constexpr std::string_view kMessage = "00000000-0000-0000-0000-0000000000e2";
constexpr std::string_view kUser = "00000000-0000-0000-0000-0000000000c1";
constexpr std::string_view kInstance = "00000000-0000-0000-0000-0000000000b1";
constexpr std::string_view kReply =
    "INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES "
    "('00000000-0000-0000-0000-0000000000e2', '00000000-0000-0000-0000-0000000000d1', "
    "'assistant', 'x');";

constexpr std::string_view kModels = R"(
[tasks.insight_extraction]
model = "fake/facts"
filter_prompt = "facts, please"
[tasks.profile_rebuild]
model = "fake/profile"
[tasks.character_insight_extraction]
model = "fake/her-facts"
filter_prompt = "her facts"
[tasks.character_insight_structuring]
model = "fake/her-fields"
[tasks.user_insight_extraction]
model = "fake/his-facts"
filter_prompt = "his facts"
[tasks.user_insight_structuring]
model = "fake/his-fields"
)";

InsightTurn turn(std::string_view user_msg = "周末去爬山", std::string_view reply = "真好") {
  return {
      .session_id = id(kSession),
      .message_id = id(kMessage),
      .user_msg = std::string(user_msg),
      .assistant_msg = std::string(reply),
      .audit_user = "client-1",
  };
}

// The two chains of a relationship, which mirror each other.
struct Chain {
  std::string_view who;
  std::string_view facts_model;
  std::string_view fields_model;
  asio::awaitable<void> (*run)(eros::server::AppState, InsightTurn, eros::core::Uuid,
                               eros::core::Uuid);
};
constexpr Chain kCharacter{
    .who = "character",
    .facts_model = "fake/her-facts",
    .fields_model = "fake/her-fields",
    .run = pipeline::extract_character_insights,
};
constexpr Chain kUserChain{
    .who = "user",
    .facts_model = "fake/his-facts",
    .fields_model = "fake/his-fields",
    .run = pipeline::extract_user_insights,
};

void run(Bench& bench, const Chain& chain, InsightTurn of = turn()) {
  bench.run(chain.run(bench.state(), std::move(of), id(kSession), id(kInstance)));
}

// The audit rows of a chain, in the order of its stages.
std::string events(Bench& bench, std::string_view who) {
  return bench.text(std::format(
      "SELECT COALESCE(string_agg(concat_ws('|', stage, status, COALESCE(payload::text, 'NULL')), "
      "E'\\n' ORDER BY stage), '') FROM engine.{}_insights_events",
      who));
}

} // namespace

TEST_CASE("insights::the_human_chain_reads_what_can_be_read", "[db]") {
  struct Case {
    std::string answer;
    std::string event;
    int ledger;
    int ignored = 0;
  };
  const std::string fact = R"({"content":"爱爬山","domain":"hobby"})";
  const std::string stored = R"({"facts": [{"domain": "hobby", "content": "爱爬山"}]})";
  const std::vector<Case> cases{
      {
          .answer = R"({"facts":[)" + fact + "]}",
          .event = "facts|ok|" + stored,
          .ledger = 1,
      },
      {
          .answer = "```json\n{\"facts\":[" + fact + "]}\n```",
          .event = "facts|ok|" + stored,
          .ledger = 1,
      },
      {
          .answer = "好的，结果是 {\"facts\":[" + fact + "]}，请查收",
          .event = "facts|ok|" + stored,
          .ledger = 1,
      },
      // Items that are no fact are left out of the ledger and kept in the row.
      {
          .answer = R"({"facts":["爱爬山"]})",
          .event = R"(facts|empty|{"facts": ["爱爬山"]})",
          .ledger = 0,
          .ignored = 1,
      },
      {
          .answer = R"({"facts":[{"content":" "},{"content":"爱爬山"},3]})",
          .event = R"(facts|ok|{"facts": [{"content": " "}, {"content": "爱爬山"}, 3]})",
          .ledger = 1,
          .ignored = 2,
      },
      // Any label but the vocabulary's folds.
      {
          .answer = R"({"facts":[{"content":"爱爬山","domain":7}]})",
          .event = R"(facts|ok|{"facts": [{"domain": 7, "content": "爱爬山"}]})",
          .ledger = 1,
      },
      {
          .answer = R"({"facts":{"content":"爱爬山"}})",
          .event = R"(facts|empty|{"facts": {"content": "爱爬山"}})",
          .ledger = 0,
      },
      {
          .answer = R"({"facts":null})",
          .event = R"(facts|empty|{"facts": null})",
          .ledger = 0,
      },
      {
          .answer = R"({"fact":[]})",
          .event = R"(facts|empty|{"facts": []})",
          .ledger = 0,
      },
      // An array is JSON, so the object in it is not looked for.
      {
          .answer = "[" + fact + "]",
          .event = R"(facts|empty|{"facts": []})",
          .ledger = 0,
      },
      {
          .answer = R"({"facts":[)",
          .event = "facts|parse_error|NULL",
          .ledger = 0,
      },
      {
          .answer = "没有什么值得记的",
          .event = "facts|parse_error|NULL",
          .ledger = 0,
      },
  };
  std::vector<Value> rules;
  rules.reserve(cases.size());
  for (const Case& one : cases) {
    rules.push_back(says("fake/facts", one.answer, std::format("gen-{}", rules.size())));
  }
  Bench bench(script(rules), kModels, kReply);
  for (const Case& one : cases) {
    INFO(one.answer);
    const auto before = bench.logged().size();
    bench.run(pipeline::extract_insights(bench.state(), turn(), id(kUser)));
    CHECK(events(bench, "human") == one.event);
    CHECK(bench.text("SELECT count(*)::text FROM engine.human_facts") ==
          std::to_string(one.ledger));
    CHECK(bench.text("SELECT COALESCE(sum(pending_facts), 0)::text FROM "
                     "engine.human_profile_state") == std::to_string(one.ledger));
    CHECK(bench.logged().substr(before).contains(
              std::format("(a prompt still on the string-array contract yields only these) "
                          "ignored={}\n",
                          one.ignored)) == (one.ignored > 0));
    bench.sql("DELETE FROM engine.human_insights_events; DELETE FROM engine.human_facts; DELETE "
              "FROM engine.human_profile_state;");
  }
}

TEST_CASE("insights::the_human_chain_links_what_it_writes", "[db]") {
  Bench bench(script({says("fake/facts", R"({"facts":[{"content":"爱爬山"}]})", "gen-1")}), kModels,
              kReply);
  bench.run(pipeline::extract_insights(bench.state(), turn(), id(kUser)));
  CHECK(bench.text("SELECT concat_ws('|', e.user_id, e.session_id, e.message_id, "
                   "e.generation_id, f.first_run_id = e.run_id, f.first_session_id, "
                   "f.first_message_id) FROM engine.human_insights_events e, engine.human_facts "
                   "f") == std::format("{0}|{1}|{2}|gen-1|t|{1}|{2}", kUser, kSession, kMessage));
  CHECK(bench.text("SELECT concat_ws('|', task, session_id) FROM engine.llm_generations") ==
        std::format("insight_extraction|{}", kSession));
  const Value body = bench.provider().requests().at(0)["body"];
  CHECK(body["user"] == "client-1");
  CHECK_FALSE(body.contains("response_format"));
  CHECK(body["messages"][0]["content"] == "facts, please");
  CHECK(body["messages"][1]["content"] == "用户: 周末去爬山\nAI:   真好");
}

TEST_CASE("insights::a_chain_without_input_section_or_answer_does_nothing", "[db]") {
  Bench bench(script({refuses("fake/facts"), refuses("fake/her-facts"), refuses("fake/his-facts")}),
              kModels, kReply);
  const auto asked = [&bench] {
    return std::format("{} {} {}", bench.asked("fake/facts"), bench.asked("fake/her-facts"),
                       bench.asked("fake/his-facts"));
  };
  const auto run_all = [&bench](const InsightTurn& of) {
    bench.run(pipeline::extract_insights(bench.state(), of, id(kUser)));
    run(bench, kCharacter, of);
    run(bench, kUserChain, of);
  };
  run_all(turn("  ", "　"));
  CHECK(asked() == "0 0 0");
  run_all(turn("  "));
  CHECK(asked() == "0 1 0");
  run_all(turn("周末去爬山", " "));
  CHECK(asked() == "1 1 0");
  run_all(turn());
  CHECK(asked() == "2 2 1");
  // A call that was not answered leaves a log line and no row.
  for (const char* who : {"human", "character", "user"}) {
    CHECK(events(bench, who).empty());
  }
  for (const char* line : {
           "WARN eros_engine_cpp: fact extraction LLM call failed: ",
           "WARN eros_engine_cpp: character fact extraction LLM call failed: ",
           "WARN eros_engine_cpp: user fact extraction LLM call failed: ",
       }) {
    CHECK(bench.logged().contains(line));
  }

  Bench off(script({}), "", kReply);
  off.run(pipeline::extract_insights(off.state(), turn(), id(kUser)));
  run(off, kCharacter);
  run(off, kUserChain);
  CHECK(off.provider().requests().empty());
}

TEST_CASE("insights::the_relationship_chains_read_what_can_be_read", "[db]") {
  struct Case {
    std::string facts;
    // No structuring call when empty.
    std::string fields;
    std::string events;
    // The profile's location, "-" for a row without one, "" for no row.
    std::string location;
  };
  const std::string facts = R"({"facts":["住在东京"],"details":[{"n":1}]})";
  const std::string extracted = R"(extraction|ok|{"facts": ["住在东京"], "details": [{"n": 1}]})";
  const std::string filled = "\nstructuring|ok|{\"location\": \"东京\", \"_existing_keys\": []}";
  const auto cases_of = [&](const Chain& chain) {
    // JSON that is no object: only the character chain looks inside it.
    const bool looks_inside = chain.who == "character";
    return std::vector<Case>{
        {
            .facts = facts,
            .fields = R"({"location":"东京"})",
            .events = extracted + filled,
            .location = "东京",
        },
        {
            .facts = "```json\n" + facts + "\n```",
            .fields = "结果：\n```\n{\"location\":\"东京\"}\n```",
            .events = extracted + filled,
            .location = "东京",
        },
        {
            .facts = facts,
            .fields = R"([{"location":"东京"}])",
            .events =
                extracted +
                (looks_inside ? filled
                              : "\nstructuring|parse_error|{\"raw\": \"[{\\\"location\\\":\\\"东京"
                                "\\\"}]\"}"),
            .location = looks_inside ? "东京" : "",
        },
        {
            .facts = facts,
            .fields = "{}",
            .events = extracted + "\nstructuring|empty|{\"_existing_keys\": []}",
            .location = "",
        },
        // A field of the wrong type is not written.
        {
            .facts = facts,
            .fields = R"({"location":5,"likes":"x"})",
            .events =
                extracted +
                "\nstructuring|ok|{\"likes\": \"x\", \"location\": 5, \"_existing_keys\": []}",
            .location = "",
        },
        {
            .facts = facts,
            .fields = "抱歉",
            .events = extracted + "\nstructuring|parse_error|{\"raw\": \"抱歉\"}",
            .location = "",
        },
        // Items that are no string are dropped, and `details` that is no array.
        {
            .facts = R"({"facts":["住在东京",1,{"content":"x"}],"details":{"n":1}})",
            .fields = R"({"location":"东京"})",
            .events = "extraction|ok|{\"facts\": [\"住在东京\"], \"details\": []}" + filled,
            .location = "东京",
        },
        {
            .facts = R"({"facts":[{"content":"住在东京"}]})",
            .fields = "",
            .events = R"(extraction|empty|{"facts": [], "details": []})",
            .location = "",
        },
        {
            .facts = R"({"facts":"住在东京"})",
            .fields = "",
            .events = R"(extraction|empty|{"facts": [], "details": []})",
            .location = "",
        },
        {
            .facts = "[]",
            .fields = "",
            .events = R"(extraction|empty|{"facts": [], "details": []})",
            .location = "",
        },
        {
            .facts = "抱歉",
            .fields = "",
            .events = R"(extraction|parse_error|{"raw": "抱歉"})",
            .location = "",
        },
    };
  };
  for (const Chain& chain : {kCharacter, kUserChain}) {
    const auto cases = cases_of(chain);
    std::vector<Value> rules;
    for (const Case& one : cases) {
      const auto n = rules.size();
      rules.push_back(says(chain.facts_model, one.facts, std::format("gen-{}", n)));
      if (!one.fields.empty()) {
        rules.push_back(says(chain.fields_model, one.fields, std::format("gen-{}-b", n)));
      }
    }
    Bench bench(script(rules), kModels, kReply);
    for (const Case& one : cases) {
      INFO(chain.who << ": " << one.facts << " / " << one.fields);
      const auto asked = bench.asked(chain.fields_model);
      run(bench, chain);
      CHECK(events(bench, chain.who) == one.events);
      CHECK(bench.asked(chain.fields_model) - asked == (one.fields.empty() ? 0 : 1));
      CHECK(bench.text(std::format("SELECT COALESCE((SELECT COALESCE(location, '-') FROM "
                                   "engine.{}_insights), '')",
                                   chain.who)) == one.location);
      bench.sql(std::format("DELETE FROM engine.{0}_insights_events; DELETE FROM "
                            "engine.{0}_insights;",
                            chain.who));
    }
  }
}

TEST_CASE("insights::a_second_run_is_given_the_stored_profile", "[db]") {
  for (const Chain& chain : {kCharacter, kUserChain}) {
    Bench bench(script({
                    says(chain.facts_model, R"({"facts":["住在东京"]})", "gen-1"),
                    says(chain.fields_model, R"({"location":"东京"})", "gen-2"),
                    says(chain.facts_model, R"({"facts":["是编辑"]})", "gen-3"),
                    says(chain.fields_model, R"({"occupation":"编辑"})", "gen-4"),
                }),
                kModels, kReply);
    INFO(chain.who);
    run(bench, chain);
    run(bench, chain);
    const Value second = bench.provider().requests().at(3)["body"];
    REQUIRE(second["messages"].size() == 1);
    CHECK(second["messages"][0]["role"] == "user");
    CHECK(second["messages"][0]["content"].get<std::string>().contains("是编辑"));
    CHECK(second["messages"][0]["content"].get<std::string>().contains("东京"));
    CHECK(bench.text(std::format("SELECT concat_ws('|', location, occupation) FROM "
                                 "engine.{}_insights",
                                 chain.who)) == "东京|编辑");
    // The rows of one run share its id, and the last says which fields it was given.
    CHECK(bench.text(std::format("SELECT concat_ws('|', count(DISTINCT run_id), count(*)) FROM "
                                 "engine.{}_insights_events",
                                 chain.who)) == "2|4");
    CHECK(bench.text(std::format("SELECT payload->>'_existing_keys' FROM "
                                 "engine.{}_insights_events WHERE generation_id = 'gen-4'",
                                 chain.who)) == R"(["location"])");
  }
}

// Without the stored profile the answer would replace what it holds: no second call is made.
TEST_CASE("insights::a_failed_read_of_the_profile_ends_the_run", "[db]") {
  for (const Chain& chain : {kCharacter, kUserChain}) {
    Bench bench(script({says(chain.facts_model, R"({"facts":["住在东京"]})", "gen-1")}), kModels,
                kReply);
    bench.sql(std::format("ALTER TABLE engine.{}_insights RENAME TO gone;", chain.who));
    run(bench, chain);
    CHECK(bench.asked(chain.fields_model) == 0);
    CHECK(bench.logged().contains(std::format(
        "WARN eros_engine_cpp: {}_insights load failed, skipping structuring: ", chain.who)));
  }
}

TEST_CASE("insights::an_archive_during_the_calls_keeps_the_profile_out", "[db]") {
  using namespace asio::experimental::awaitable_operators;
  for (const Chain& chain : {kCharacter, kUserChain}) {
    Bench bench(script({
                    says(chain.facts_model, R"({"facts":["住在东京"]})", "gen-1"),
                    says_late(chain.fields_model, R"({"location":"东京"})", "gen-2",
                              std::chrono::milliseconds(700)),
                }),
                kModels, kReply);
    bench.run(chain.run(bench.state(), turn(), id(kSession), id(kInstance)) &&
              bench.meanwhile(std::string(chain.fields_model),
                              "UPDATE engine.chat_sessions SET archived = true;"));
    INFO(chain.who);
    CHECK(bench.text(std::format("SELECT count(*)::text FROM engine.{}_insights_events",
                                 chain.who)) == "2");
    CHECK(bench.text(std::format("SELECT count(*)::text FROM engine.{}_insights", chain.who)) ==
          "0");
    CHECK_FALSE(bench.logged().contains("WARN"));
  }
}

// Both turns reach the count at which a rebuild is due. One holds the claim, so the other does not
// ask again.
TEST_CASE("insights::two_turns_at_the_threshold_rebuild_once", "[db]") {
  using namespace asio::experimental::awaitable_operators;
  Bench bench(script({
                  says("fake/facts", R"({"facts":[{"content":"爱爬山"}]})", "gen-1"),
                  says("fake/facts", R"({"facts":[{"content":"爱喝茶"}]})", "gen-2"),
                  says_late("fake/profile", R"({"interests":["爬山"]})", "gen-3",
                            std::chrono::milliseconds(700)),
              }),
              kModels,
              std::string(kReply) +
                  std::format("INSERT INTO engine.human_profile_state (user_id, pending_facts, "
                              "last_fact_at) VALUES ('{}', 19, now());",
                              kUser));
  bench.run(pipeline::extract_insights(bench.state(), turn(), id(kUser)) &&
            pipeline::extract_insights(bench.state(), turn(), id(kUser)));
  CHECK(bench.asked("fake/profile") == 1);
  CHECK(bench.text("SELECT interests::text FROM engine.human_insights") == "{爬山}");
  CHECK(bench.text("SELECT concat_ws('|', pending_facts, claimed_at IS NULL) FROM "
                   "engine.human_profile_state") == "0|t");
  CHECK(bench.text("SELECT count(*)::text FROM engine.human_facts") == "2");
}

TEST_CASE("insights::one_fact_short_of_the_threshold_waits", "[db]") {
  Bench bench(script({says("fake/facts", R"({"facts":[{"content":"爱爬山"}]})", "gen-1")}), kModels,
              std::string(kReply) +
                  std::format("INSERT INTO engine.human_profile_state (user_id, pending_facts, "
                              "last_fact_at) VALUES ('{}', 18, now());",
                              kUser));
  bench.run(pipeline::extract_insights(bench.state(), turn(), id(kUser)));
  CHECK(bench.asked("fake/profile") == 0);
  CHECK(bench.text("SELECT pending_facts::text FROM engine.human_profile_state") == "19");
}
