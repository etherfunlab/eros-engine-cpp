// SPDX-License-Identifier: MIT
// The `chat_reaction` call: what the model is asked, how its answer is read, and where her emoji
// is written.
#include "app_state.hpp"
#include "config/env.hpp"
#include "pipeline/reaction.hpp"
#include "support/filter_turn.hpp"
#include "support/repo_test.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/persona.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace pipeline = eros::server::pipeline;
namespace reaction = pipeline::reaction;
using eros::core::Uuid;
using eros::core::Value;
using eros::server::AppState;
using eros::server::reaction::ReactionAllowlist;
using eros::server::testing::answers;
using eros::server::testing::answers_nothing;
using eros::server::testing::fails;
using eros::server::testing::FilterTurn;
using eros::server::testing::script;
using eros::server::testing::turn_message;
using eros::server::testing::turn_session;
using eros::server::testing::unwrap;
using eros::store::testing::id;

using Texts = std::vector<std::string>;

constexpr std::string_view kConfig = R"(
[tasks.chat_reaction]
model = "react/one"
fallback = ["react/two"]
temperature = 0.4
max_tokens = 60
filter_prompt = "PICK ONE"
)";

constexpr std::string_view kSecond = R"({"emoji":"🎉"})";

eros::core::CompanionPersona persona(FilterTurn& turn) {
  auto loaded = turn.run(eros::store::repo::persona::load_companion(
      turn.state().pool, id("00000000-0000-0000-0000-0000000000b1")));
  return unwrap(std::move(loaded.value()));
}

std::optional<std::string> react(FilterTurn& turn, const AppState& state,
                                 std::optional<std::string> client_id = std::nullopt) {
  return turn.run(reaction::react({
      .state = state,
      .c = unwrap(state.model_config->resolve_reaction()),
      .persona = persona(turn),
      .session_id = turn_session(),
      .user_message_id = turn_message(),
      .user_line = "我升职了",
      .reply = "恭喜你呀",
      .romance_compatible = false,
      .client_id = std::move(client_id),
  }));
}
std::optional<std::string> react(FilterTurn& turn) { return react(turn, turn.state()); }

// The turn's reaction and whether it has a time.
std::string stored(FilterTurn& turn) {
  return turn.text("SELECT concat_ws('|', COALESCE(reaction, '-'), reacted_at IS NOT NULL) FROM "
                   "engine.chat_messages WHERE role = 'user' AND id = '" +
                   turn_message().to_string() + "'");
}

std::string generations(FilterTurn& turn) {
  return turn.text("SELECT COALESCE(string_agg(concat_ws('|', task, session_id, generation_id, "
                   "model, served_model), ','), '') FROM engine.llm_generations");
}

std::string user_payload(const FilterTurn& turn) {
  return turn.provider().requests().at(0)["body"]["messages"][1]["content"].get<std::string>();
}

} // namespace

TEST_CASE("pipeline_reaction::the_payload") {
  constexpr std::array<std::string_view, 2> kAllowed{"👍", "❤️"};
  CHECK(reaction::payload("[角色人格] Mia，24岁\n", "用户: 在吗\nAI: 在", "我升职了", "恭喜你呀",
                          "", std::nullopt) ==
        "[角色人格] Mia，24岁\n\n[最近对话]\n用户: 在吗\nAI: 在\n\n"
        "[对方这条消息]\n我升职了\n\n[她的回复]\n恭喜你呀");
  CHECK(reaction::payload(" ", " ", "hi ", " 嗨", " \n", kAllowed) ==
        "[最近对话]\n（无）\n\n[对方这条消息]\nhi \n\n[她的回复]\n 嗨\n\n[可用表情]\n👍 ❤️");
  CHECK(reaction::payload("", "", "我升职了", reaction::NONE, "小美：恭喜！\n", kAllowed)
            .ends_with("[她的回复]\n（无）\n\n[群友的回复]\n小美：恭喜！\n\n\n[可用表情]\n👍 ❤️"));
}

TEST_CASE("pipeline_reaction::reads_the_emoji_of_an_answer") {
  using reaction::parse_emoji;
  CHECK(parse_emoji(R"({"emoji":"❤️"})") == "❤️");
  CHECK(parse_emoji("```json\n{\"emoji\": \"🎉\"}\n```") == "🎉");
  CHECK(parse_emoji(R"(好的 {"emoji":"👍"} 就这个)") == "👍");
  CHECK(parse_emoji(R"({"emoji":""})") == "");
  CHECK(parse_emoji(R"({"why":{"n":1},"emoji":" 👍 "})") == " 👍 ");
  CHECK(parse_emoji(R"({"emoji":"\ud83d\udc4d"})") == "👍");
  // serde reads a struct from a sequence too.
  CHECK(parse_emoji(R"(["👍"])") == "👍");
  for (const std::string_view answer : {
           "",
           "nope",
           "👍",
           R"("👍")",
           R"({"other":"❤️"})",
           R"({"Emoji":"❤️"})",
           R"({"emoji":null})",
           R"({"emoji":["👍"]})",
           R"({"emoji":"👍","emoji":"👍"})",
           R"(["👍","👍"])",
           R"({"emoji":"👍")",
           // The first object is the one that is read.
           R"({"n":1} {"emoji":"👍"})",
           R"({"answer":{"emoji":"👍"}})",
       }) {
    INFO(answer);
    CHECK(parse_emoji(answer) == std::nullopt);
  }
}

TEST_CASE("pipeline_reaction::her_emoji_lands_on_the_message", "[db]") {
  FilterTurn turn(
      script({answers("react/one", R"({"emoji":" ❤ "})")}), kConfig,
      "INSERT INTO engine.chat_messages (session_id, role, content, sent_at) VALUES "
      "('00000000-0000-0000-0000-0000000000d1', 'user', '在吗', '2026-12-01T10:00:00Z');");
  // Unqualified in the answer, fully qualified once stored.
  CHECK(react(turn, turn.state(), "client-1") == "❤️");
  CHECK(stored(turn) == "❤️|t");
  CHECK(generations(turn) == std::format("chat_reaction|{}|gen-react/one|react/one|react/one",
                                         turn_session().to_string()));
  const auto requests = turn.provider().requests();
  REQUIRE(requests.size() == 1);
  const Value& body = requests[0]["body"];
  CHECK(body["messages"][0]["role"] == "system");
  CHECK(body["messages"][0]["content"] == "PICK ONE");
  CHECK(body["max_tokens"] == 60);
  CHECK(body["user"] == "client-1");
  CHECK(body["session_id"] == turn_session().to_string());
  CHECK_FALSE(body.value("stream", false));
  const std::string payload = user_payload(turn);
  INFO(payload);
  CHECK(payload.starts_with("[角色人格] Aria"));
  // The transcript ends before the message.
  CHECK(payload.ends_with(
      "\n\n[最近对话]\n用户: 在吗\n\n[对方这条消息]\n我升职了\n\n[她的回复]\n恭喜你呀"));
}

// Any answer settles it: the second model would react every time.
TEST_CASE("pipeline_reaction::an_answer_without_a_usable_emoji_ends_it", "[db]") {
  std::string answer;
  SECTION("none") { answer = R"({"emoji":""})"; }
  SECTION("two") { answer = R"({"emoji":"❤️🔥"})"; }
  SECTION("words beside it") { answer = R"({"emoji":"❤️ yes"})"; }
  SECTION("a name") { answer = R"({"emoji":":heart:"})"; }
  SECTION("prose") { answer = "sure thing"; }
  FilterTurn turn(script({answers("react/one", answer), answers("react/two", kSecond)}), kConfig);
  CHECK(react(turn) == std::nullopt);
  CHECK(stored(turn) == "-|f");
  CHECK(turn.asked() == Texts{"react/one"});
  CHECK(generations(turn).starts_with("chat_reaction|"));
}

TEST_CASE("pipeline_reaction::the_range_of_the_deployment", "[db]") {
  const auto narrowed = [](const FilterTurn& turn) {
    AppState state = turn.state();
    auto env = std::make_shared<eros::server::config::Env>();
    env->reaction_emoji = ReactionAllowlist::parse("👍,❤️").value();
    state.config = std::move(env);
    return state;
  };
  SECTION("an emoji outside it") {
    FilterTurn turn(script({answers("react/one", R"({"emoji":"🔥"})")}), kConfig);
    CHECK(react(turn, narrowed(turn)) == std::nullopt);
    CHECK(stored(turn) == "-|f");
    CHECK(user_payload(turn).ends_with("[可用表情]\n👍 ❤️"));
  }
  SECTION("a skin tone of one within it") {
    FilterTurn turn(script({answers("react/one", R"({"emoji":"👍🏽"})")}), kConfig);
    CHECK(react(turn, narrowed(turn)) == "👍🏽");
  }
}

TEST_CASE("pipeline_reaction::the_next_model_is_asked_when_a_call_fails", "[db]") {
  SECTION("the second answers") {
    FilterTurn turn(script({fails("react/one", 500), answers("react/two", kSecond)}), kConfig);
    CHECK(react(turn) == "🎉");
    CHECK(turn.asked() == Texts{"react/one", "react/two"});
    CHECK(generations(turn).ends_with("|gen-react/two|react/two|react/two"));
  }
  SECTION("none is left") {
    FilterTurn turn(script({fails("react/one", 500), fails("react/two", 503)}), kConfig);
    CHECK(react(turn) == std::nullopt);
    CHECK(stored(turn) == "-|f");
    CHECK(generations(turn).empty());
  }
  SECTION("after fifteen seconds") {
    FilterTurn turn(script({answers_nothing("react/one", "stall"), answers("react/two", kSecond)}),
                    kConfig);
    CHECK(react(turn) == "🎉");
  }
}

TEST_CASE("pipeline_reaction::a_write_that_is_refused", "[db]") {
  std::string sql;
  std::string left = "-|f";
  SECTION("she has reacted") {
    sql = "UPDATE engine.chat_messages SET reaction = '👍', reacted_at = now();";
    left = "👍|t";
  }
  SECTION("the session is archived") { sql = "UPDATE engine.chat_sessions SET archived = true;"; }
  SECTION("the write fails") {
    sql = "ALTER TABLE engine.chat_messages ADD CONSTRAINT refuse CHECK (reaction IS NULL);";
  }
  FilterTurn turn(script({answers("react/one", kSecond)}), kConfig, sql);
  CHECK(react(turn) == std::nullopt);
  CHECK(stored(turn) == left);
}

TEST_CASE("pipeline_reaction::a_member_of_a_group", "[db]") {
  constexpr std::string_view kGroup = "00000000-0000-0000-0000-0000000000d7";
  constexpr std::string_view kLine = "00000000-0000-0000-0000-0000000000e7";
  const std::string seed = std::format(
      "INSERT INTO engine.chat_sessions (id, user_id, channel) VALUES ('{0}', "
      "'00000000-0000-0000-0000-0000000000c1', 'group'); INSERT INTO engine.chat_session_members "
      "(group_session_id, member_session_id) VALUES ('{0}', '{1}'); INSERT INTO "
      "engine.chat_messages (id, session_id, role, content) VALUES ('{2}', '{0}', 'user', "
      "'我升职了');",
      kGroup, turn_session().to_string(), kLine);
  const auto react_in_group = [&](FilterTurn& turn) {
    return turn.run(reaction::react_in_group({
        .state = turn.state(),
        .c = unwrap(turn.state().model_config->resolve_reaction()),
        .persona = persona(turn),
        .group_session_id = id(kGroup),
        .member_session_id = turn_session(),
        .user_message_id = id(kLine),
        .transcript = "用户: 在吗\nMia: 在",
        .user_line = "我升职了",
        .reply = std::string(reaction::NONE),
        .others = "小美：恭喜！",
        .client_id = std::nullopt,
    }));
  };
  const auto reactions = [](FilterTurn& turn) {
    return turn.text("SELECT COALESCE(string_agg(concat_ws('|', message_id, member_session_id, "
                     "emoji), ','), '') FROM engine.chat_message_reactions");
  };
  SECTION("her first emoji stays") {
    FilterTurn turn(script({answers("react/one", kSecond)}), kConfig, seed);
    const std::string hers = std::format("{}|{}|🎉", kLine, turn_session().to_string());
    CHECK(react_in_group(turn) == "🎉");
    CHECK(reactions(turn) == hers);
    CHECK(turn.text("SELECT count(reaction)::text FROM engine.chat_messages") == "0");
    CHECK(generations(turn) ==
          std::format("chat_reaction|{}|gen-react/one|react/one|react/one", kGroup));
    const std::string payload = user_payload(turn);
    INFO(payload);
    CHECK(payload.starts_with("[角色人格] Aria"));
    CHECK(payload.ends_with("\n\n[最近对话]\n用户: 在吗\nMia: 在\n\n[对方这条消息]\n我升职了\n\n"
                            "[她的回复]\n（无）\n\n[群友的回复]\n小美：恭喜！"));
    CHECK(react_in_group(turn) == std::nullopt);
    CHECK(reactions(turn) == hers);
  }
  SECTION("no emoji") {
    FilterTurn turn(script({answers("react/one", R"({"emoji":"ok"})")}), kConfig, seed);
    CHECK(react_in_group(turn) == std::nullopt);
    CHECK(reactions(turn).empty());
  }
  SECTION("her own session is archived") {
    FilterTurn turn(script({answers("react/one", kSecond)}), kConfig,
                    seed + "UPDATE engine.chat_sessions SET archived = true WHERE id = '" +
                        turn_session().to_string() + "';");
    CHECK(react_in_group(turn) == std::nullopt);
    CHECK(reactions(turn).empty());
  }
}
