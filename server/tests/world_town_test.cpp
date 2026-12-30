// SPDX-License-Identifier: MIT
// The town: the payloads of its two calls, and its ticks over a migrated database and the fake
// provider.
#include "config/env.hpp"
#include "pipeline/world.hpp"
#include "pipeline/world_town.hpp"
#include "support/repo_test.hpp"
#include "support/world_app.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/world.hpp"
#include "eros/store/repo/world_town.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace core = eros::core;
namespace repo = eros::store::repo::world_town;
namespace town = eros::server::pipeline::world_town;
using core::Value;
using eros::server::testing::answer_rule;
using eros::server::testing::data_of;
using eros::server::testing::kAria;
using eros::server::testing::kOwner;
using eros::server::testing::kRin;
using eros::server::testing::take;
using eros::server::testing::World;
using eros::store::repo::world::RosterEntry;
using eros::store::testing::id;

constexpr std::string_view kPost = "00000000-0000-0000-0000-0000000000f1";
constexpr std::string_view kOther = "00000000-0000-0000-0000-0000000000f2";

// The comment round's rules under a custom worldview, as one line.
constexpr std::string_view kRules =
    "规则：1) 只使用给出的 post_id 和 instance_id；发帖者不评论自己的贴子。2) 评论要符合 seed "
    "里的角色关系；贴子下有用户（user）留言时，角色可以自然回应它。3) 输出 0 到 N "
    "条评论；没有值得评论的就输出空数组。每条评论一两句话，口语化。4) 评论的语气与内容必须符合 "
    "worldview 描述的世界观，不得出现与其冲突的时代或科技元素。";
constexpr std::string_view kReplyHead =
    "你是贴文作者「Aria」。用户（author 为 user "
    "的留言）在你的贴文下留了言，请以作者身份自然回应最近的用户留言。只输出评论正文，一两句话，口语"
    "化，";

RosterEntry entry(std::string_view name, std::string_view art, std::string_view instance) {
  return {
      .instance_id = id(instance),
      .name = std::string(name),
      .tip_personality = "温柔",
      .art_metadata = Value::parse(art),
  };
}

repo::FeedPost post_of(std::string_view content) {
  return {
      .post_id = id(kPost),
      .instance_id = id(kAria),
      .author_name = "Aria",
      .content = std::string(content),
      .published_at = {},
  };
}

repo::FeedComment comment_of(std::string_view post, std::optional<std::string> author) {
  return {
      .comment_id = {},
      .post_id = id(post),
      .author_instance_id = std::nullopt,
      .author_name = std::move(author),
      .content = "恭喜",
      .created_at = {},
  };
}

// Aria's post, published `ago`, and the user's comment on it, 3 minutes old.
std::string post_sql(std::string_view ago = "10 minutes") {
  return std::format(
      "UPDATE engine.world_states SET seed = '{{\"arc\":\"a\"}}'; INSERT INTO engine.world_posts "
      "(id, owner_uid, instance_id, content, scheduled_at, published_at, last_user_comment_at) "
      "VALUES ('{0}', '{1}', '{2}', '开店了', now(), now() - interval '{3}', now() - interval '3 "
      "minutes'); INSERT INTO engine.world_post_comments (post_id, content, created_at) VALUES "
      "('{0}', '好看！', now() - interval '3 minutes');",
      kPost, kOwner, kAria, ago);
}

void tick(World& w) {
  const auto& config = *w.state().model_config;
  w.run(town::run_tick(w.state(), config.resolve_world_comment(), config.resolve_world_reply()));
}

std::string comments(World& w, std::string_view source) {
  return w.one<std::string>(
      std::format("SELECT coalesce(string_agg(author_instance_id || ':' || content, ',' ORDER BY "
                  "created_at, id), '') FROM engine.world_post_comments WHERE source = '{}'",
                  source));
}

} // namespace

TEST_CASE("world_town::parse_comment_output") {
  const auto count = [](std::string_view raw) -> std::optional<std::size_t> {
    const auto out = town::parse_comment_output(raw);
    return out ? std::optional{out->size()} : std::nullopt;
  };
  CHECK(count(R"({"comments":[]})") == 0);
  CHECK(count("好的：\n```json\n{\"comments\":[1,{}]}\n```") == 2);
  CHECK(count(R"(本轮 {"comments":["x"],"why":"y"} 完)") == 1);
  CHECK_FALSE(count("nope").has_value());
  CHECK_FALSE(count("{}").has_value());
  CHECK_FALSE(count(R"({"comments":null})").has_value());
  CHECK_FALSE(count(R"({"comments":{}})").has_value());
}

TEST_CASE("world_town::comment_round_payload") {
  const Value seed = Value::parse(R"({"arc":"a"})");
  const std::vector<repo::FeedPost> posts{post_of("开店了")};
  const std::vector<repo::FeedComment> thread{
      comment_of(kPost, std::nullopt),
      comment_of(kPost, "Rin"),
      comment_of(kOther, "x"),
  };
  const std::vector<RosterEntry> plain{
      entry("Aria", "{}", kAria),
      entry("Rin", R"({"setting":"nowhere","cute":true})", kRin),
  };
  const Value data = Value::parse(std::format(
      R"({{"seed":{{"arc":"a"}},"personas":[
             {{"instance_id":"{0}","name":"Aria","personality":"温柔"}},
             {{"instance_id":"{1}","name":"Rin","personality":"温柔"}}],
           "posts":[{{"post_id":"{2}","author_instance_id":"{0}","author":"Aria",
                      "content":"开店了","comments":[{{"author":"user","content":"恭喜"}},
                                                     {{"author":"Rin","content":"恭喜"}}]}}],
           "worldview":"现代都市"}})",
      kAria, kRin, kPost));
  CHECK(town::comment_round_payload(seed, plain, posts, thread, "现代都市") ==
        std::format("为这个世界的贴文串生成新一轮评论。\n\n{}\n\n{}", data.dump(2), kRules));

  const std::vector<RosterEntry> worlds{
      entry("Aria", "{}", kAria),
      entry("Rin", R"({"setting":["shang","unclothed"]})", kRin),
  };
  const std::string both = town::comment_round_payload(seed, worlds, {}, {}, "武侠江湖");
  CHECK(data_of(both)["personas"][1]["world"] == "酒池肉林的商朝 + 没有衣服存在的纪元");
  CHECK(both.ends_with(std::format("{}；角色自带的 world 是她出身的世界，与 worldview "
                                   "冲突时以 worldview 为准。",
                                   kRules.substr(0, kRules.size() - 3))));
  for (const auto* roster : {&plain, &worlds}) {
    const std::string by_card = town::comment_round_payload(seed, *roster, {}, {}, std::nullopt);
    CHECK_FALSE(by_card.contains("worldview"));
    CHECK(by_card.ends_with(
        std::format("{}4) 每个角色评论的语气与内容必须符合她自己的 world，没有 world "
                    "的角色生活在现代，不得出现与其冲突的时代或科技元素。",
                    kRules.substr(0, kRules.find("4) ")))));
  }
}

TEST_CASE("world_town::reply_payload") {
  const Value seed = Value::parse(R"({"arc":"a"})");
  const std::vector<repo::FeedComment> thread{comment_of(kPost, std::nullopt)};
  const Value data = Value::parse(
      R"({"seed":{"arc":"a"},"post":{"author":"Aria","content":"开店了"},
          "thread":[{"author":"user","content":"恭喜"}],"worldview":"现代都市"})");
  CHECK(town::reply_payload(seed, post_of("开店了"), thread, "现代都市", std::nullopt) ==
        std::format("{}语气与内容须符合 worldview 描述的世界观。\n\n{}", kReplyHead, data.dump(2)));
  const std::string both = town::reply_payload(seed, post_of("x"), thread, "武侠江湖", "奇幻");
  CHECK(data_of(both)["post"]["world"] == "奇幻");
  CHECK(both.starts_with(std::format("{}语气与内容须符合 worldview 描述的世界观；post.world "
                                     "是你出身的世界，与 worldview 冲突时以 worldview 为准。\n\n",
                                     kReplyHead)));
  for (const std::optional<std::string>& world : {std::optional<std::string>("奇幻"), {}}) {
    const std::string p = town::reply_payload(seed, post_of("x"), thread, std::nullopt, world);
    CHECK_FALSE(p.contains("worldview"));
    CHECK(data_of(p)["post"].contains("world") == world.has_value());
    CHECK(p.starts_with(std::format(
        "{}语气与内容须符合 post.world 描述的世界，没有 post.world 就按现代。\n\n", kReplyHead)));
  }
}

TEST_CASE("world_town::response_format") {
  const Value format = town::world_comment_response_format();
  CHECK(format["json_schema"]["name"] == "world_comment_round");
  CHECK(format["json_schema"]["strict"] == false);
  CHECK(format["json_schema"]["schema"]["properties"]["comments"]["items"]["required"] ==
        Value::parse(R"(["post_id","author_instance_id","content"])"));
}

TEST_CASE("world_town::a_tick_publishes_comments_and_replies", "[db]") {
  const auto comment = [](std::string_view post, std::string_view author, std::string_view text) {
    return std::format(R"({{"post_id":"{}","author_instance_id":"{}","content":"{}"}})", post,
                       author, text);
  };
  World w(
      {
          answer_rule("fake/comment",
                      std::format(R"({{"comments":[{},{},{},{},{{"post_id":"{}"}}]}})",
                                  comment(kPost, kRin, " 恭喜！ "),
                                  comment(kPost, kAria, "谢谢自己"), comment(kOther, kRin, "x"),
                                  comment(kPost, kRin, "  "), kPost)),
          answer_rule("fake/reply", " 谢谢，下次做给你看～\n"),
      },
      post_sql() + std::format("INSERT INTO engine.world_posts (owner_uid, instance_id, "
                               "content, scheduled_at, published_at) VALUES ('{0}', '{1}', "
                               "'到点了', now(), NULL), ('{0}', '{1}', '月下旧集市', now() - "
                               "interval '2 days', now() - interval '2 days');",
                               kOwner, kAria));
  tick(w);
  INFO(w.log());
  CHECK(w.log().contains("INFO eros_engine_cpp::pipeline::world_town: world_town: posts published "
                         "published=1\n"));
  CHECK(comments(w, "round") == std::format("{}:恭喜！", kRin));
  CHECK(w.log().contains(
      std::format("world_town: malformed round comment dropped owner={}\n", kOwner)));
  CHECK(w.log().contains(
      std::format("world_town: invalid round comment dropped owner={} post={} author={}\n", kOwner,
                  kPost, kAria)));
  CHECK(w.log().contains(
      std::format("world_town: comment round persisted owner={} inserted=1\n", kOwner)));
  // The post just published is read, the old era's is not.
  const std::string round = w.payload(0);
  CHECK(round.contains("到点了"));
  CHECK_FALSE(round.contains("月下旧集市"));
  CHECK(data_of(round)["seed"]["arc"] == "a");
  // Rin commented after the user, so nobody waits for an answer any more.
  CHECK(w.requests().size() == 1);
  CHECK(comments(w, "reply").empty());
  // The round is stamped: the next tick calls nobody.
  tick(w);
  CHECK(w.requests().size() == 1);

  // A new comment, old enough, is answered by the author, once per cooldown.
  w.sql(std::format("INSERT INTO engine.world_post_comments (post_id, content, created_at) VALUES "
                    "('{0}', '还开着吗', clock_timestamp()); UPDATE engine.world_post_comments SET "
                    "created_at = created_at - interval '5 minutes'; UPDATE engine.world_posts SET "
                    "last_user_comment_at = now() - interval '4 minutes' WHERE id = '{0}'",
                    kPost));
  tick(w);
  INFO(w.log());
  CHECK(comments(w, "reply") == std::format("{}:谢谢，下次做给你看～", kAria));
  REQUIRE(w.requests().size() == 2);
  const Value request = w.requests().at(1)["body"];
  CHECK(request["user"] == eros::server::pipeline::world::WORLD_AUDIT_USER);
  CHECK(request["messages"][0]["content"] == "reply");
  CHECK_FALSE(request.contains("response_format"));
  tick(w);
  CHECK(w.requests().size() == 2);
  CHECK(w.one<std::string>("SELECT string_agg(task, ',' ORDER BY created_at) FROM "
                           "engine.llm_generations") == "world_comment,world_reply");
}

TEST_CASE("world_town::a_quiet_town_costs_no_call", "[db]") {
  World w({},
          post_sql("2 hours") +
              "UPDATE engine.world_states SET last_comment_round_at = now() - interval '61 "
              "minutes'; UPDATE engine.world_posts SET last_user_comment_at = NULL; DELETE FROM "
              "engine.world_post_comments;");
  const auto comment = take(w.state().model_config->resolve_world_comment());
  REQUIRE(w.run(town::run_comment_round(w.state(), comment, id(kOwner))).has_value());
  CHECK(w.requests().empty());
  CHECK(w.one<bool>("SELECT last_comment_round_at > now() - interval '1 minute' FROM "
                    "engine.world_states"));
}

TEST_CASE("world_town::a_round_that_does_not_parse_is_lost", "[db]") {
  World w({answer_rule("fake/comment", R"({"comments":null})")},
          post_sql() + "UPDATE engine.world_posts SET last_user_comment_at = NULL;");
  tick(w);
  CHECK(w.log().contains(std::format(
      "WARN eros_engine_cpp::pipeline::world_town: world_town: comment round failed: world_comment "
      "output did not parse owner={}\n",
      kOwner)));
  tick(w);
  CHECK(w.requests().size() == 1);
}

TEST_CASE("world_town::the_daily_cap_costs_no_cooldown", "[db]") {
  World w({answer_rule("fake/reply", "谢谢")}, post_sql());
  auto resolved = take(w.state().model_config->resolve_world_reply());
  const repo::ReplyCandidate candidate{
      .post_id = id(kPost),
      .owner_uid = id(kOwner),
      .author_instance_id = id(kAria),
  };
  resolved.daily_cap = 0;
  REQUIRE(w.run(town::run_reply(w.state(), resolved, candidate)).has_value());
  CHECK(w.requests().empty());
  CHECK(w.one<bool>("SELECT last_reply_at IS NULL FROM engine.world_posts"));
  resolved.daily_cap = 1;
  REQUIRE(w.run(town::run_reply(w.state(), resolved, candidate)).has_value());
  CHECK(comments(w, "reply") == std::format("{}:谢谢", kAria));
  CHECK_FALSE(w.one<bool>("SELECT last_reply_at IS NULL FROM engine.world_posts"));
}

TEST_CASE("world_town::a_blank_reply_waits_the_cooldown_out", "[db]") {
  World w({answer_rule("fake/reply", " \n")},
          post_sql() + "UPDATE engine.world_states SET last_comment_round_at = now();");
  tick(w);
  CHECK(w.log().contains(std::format(
      "world_town: reply failed: world_reply returned empty content post={}\n", kPost)));
  tick(w);
  CHECK(w.requests().size() == 1);
  CHECK(comments(w, "reply").empty());
}

TEST_CASE("world_town::a_new_era_while_the_model_answers", "[db]") {
  World w({answer_rule("fake/reply", "谢谢", std::chrono::milliseconds(700))}, post_sql());
  const auto resolved = take(w.state().model_config->resolve_world_reply());
  const repo::ReplyCandidate candidate{
      .post_id = id(kPost),
      .owner_uid = id(kOwner),
      .author_instance_id = id(kAria),
  };
  const auto done = w.run_while_answering(town::run_reply(w.state(), resolved, candidate), [&] {
    // The call holds no connection.
    w.run_until([&] { return w.pool().num_idle() == w.pool().size(); });
    w.sql("UPDATE engine.world_states SET worldview_set_at = now()");
  });
  CHECK(done.has_value());
  CHECK(comments(w, "reply").empty());
  CHECK(w.log().contains(std::format(
      "WARN eros_engine_cpp::pipeline::world_town: world_town: reply dropped — worldview era "
      "changed mid-flight post={}\n",
      kPost)));
}

TEST_CASE("world_town::two_workers_on_one_reply", "[db]") {
  World w({answer_rule("fake/reply", "谢谢", std::chrono::milliseconds(700))}, post_sql());
  const auto resolved = take(w.state().model_config->resolve_world_reply());
  const repo::ReplyCandidate candidate{
      .post_id = id(kPost),
      .owner_uid = id(kOwner),
      .author_instance_id = id(kAria),
  };
  const auto done = w.run_while_answering(town::run_reply(w.state(), resolved, candidate), [&] {
    CHECK(w.run(town::run_reply(w.state(), resolved, candidate)).has_value());
  });
  CHECK(done.has_value());
  CHECK(w.requests().size() == 1);
  CHECK(comments(w, "reply") == std::format("{}:谢谢", kAria));
}

TEST_CASE("world_town::the_sweeper_says_why_it_is_off", "[db]") {
  const auto last = [](const eros::server::config::Env& env, std::string_view models) {
    World w({}, "", env, models);
    town::start_sweeper(w.io().get_executor(), w.state());
    const std::string log = w.log();
    const std::size_t from = log.rfind("world_town: ");
    return log.substr(from + 12, log.size() - from - 13);
  };
  using eros::server::testing::kWorldModels;
  eros::server::config::Env env;
  env.world.tick = eros::server::config::Seconds{0};
  CHECK(last(env, kWorldModels) ==
        "world sweeper disabled (WORLD_TICK_SECS=0) — world_town sweeper inert");
  CHECK(last(env, "") == "world_director not configured — world_town sweeper inert");
  env.world.town_disabled = true;
  CHECK(last(env, "") == "world_town sweeper disabled (WORLD_TOWN_DISABLED)");
  env.world.disabled = true;
  CHECK(last(env, "") == "world_town sweeper disabled (WORLD_DISABLED)");
}

TEST_CASE("world_town::the_sweeper_ticks_at_once", "[db]") {
  World w({answer_rule("fake/comment", R"({"comments":[]})"), answer_rule("fake/reply", "谢谢")},
          post_sql());
  town::start_sweeper(w.io().get_executor(), w.state());
  w.run_until([&w] { return !comments(w, "reply").empty(); });
  CHECK(w.log().contains("INFO eros_engine_cpp::pipeline::world_town: world_town sweeper starting "
                         "comment_round=true reply_responder=true\n"));
}
