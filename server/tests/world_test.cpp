// SPDX-License-Identifier: MIT
// The world director: its payload and answer, and its rounds over a migrated database and the fake
// provider.
#include "config/env.hpp"
#include "pipeline/world.hpp"
#include "support/repo_test.hpp"
#include "support/world_app.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/world.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace core = eros::core;
namespace repo = eros::store::repo::world;
namespace world = eros::server::pipeline::world;
using core::Uuid;
using core::Value;
using eros::server::testing::answer_rule;
using eros::server::testing::data_of;
using eros::server::testing::kAria;
using eros::server::testing::kOwner;
using eros::server::testing::kRin;
using eros::server::testing::take;
using eros::server::testing::World;
using eros::store::testing::at;
using eros::store::testing::id;
using repo::RosterEntry;

// The director's rules under a custom worldview, as one line.
constexpr std::string_view kRules =
    "规则：1) 用户是场外人：可以被角色们自然提及，但绝不能编造用户做过的事或说过的话。2) seed "
    "描述角色之间的关系图与剧情弧线，供下一轮延续。3) 每个角色输出 "
    "digest（该角色视角的世界近况摘要，1-2 句）和 "
    "script_fragments（当期发生的具体事件片段，每条一句、自成一体、适合单独召回）。4) 只使用给出的 "
    "instance_id。5) 一切设定（时代、科技、地点、职业、事件）必须符合 worldview "
    "描述的世界观，不得引入与其冲突的元素。";
constexpr std::string_view kRule5ByCard =
    "5) 每个角色的设定（时代、科技、地点、职业、事件）必须符合她自己的 world，没有 world "
    "的角色生活在现代；world 不同的角色如何相遇由你安排，但不得改写任何角色的 world。";

std::string cat(std::string_view a, std::string_view b) { return std::string(a) + std::string(b); }

RosterEntry entry(std::string_view name, std::string_view art, std::string_view instance = kAria) {
  return {
      .instance_id = id(instance),
      .name = std::string(name),
      .tip_personality = std::nullopt,
      .art_metadata = Value::parse(art),
  };
}

world::DirectorInputs inputs_of(std::vector<RosterEntry> roster,
                                std::optional<std::string> worldview) {
  world::DirectorInputs in;
  in.seed = Value::parse(R"({"arc":"opening"})");
  in.roster = std::move(roster);
  in.memories = {"用户喜欢旅行"};
  in.worldview = std::move(worldview);
  return in;
}

std::string payload_of(std::vector<RosterEntry> roster, std::optional<std::string> worldview) {
  return director_user_payload(inputs_of(std::move(roster), std::move(worldview)));
}

// A round's answer in which Aria has `digest` and `fragments`.
std::string answer(std::string_view digest, std::string_view fragments = "[]",
                   std::string_view posts = "[]") {
  return std::format(
      R"({{"seed":{{"arc":"第一幕"}},"personas":[{{"instance_id":"{}","digest":"{}","script_fragments":{}}}],"posts":{}}})",
      kAria, digest, fragments, posts);
}

std::size_t round(World& w) {
  const auto resolved = take(w.state().model_config->resolve_world_director());
  const auto done = w.run(world::run_round(w.state(), resolved));
  REQUIRE(done.has_value());
  return *done;
}

// The worldview the state row was last directed under.
std::string set_hash(std::string_view worldview) {
  return std::format("UPDATE engine.world_states SET worldview_hash = '{}';",
                     world::worldview_sha256_hex(worldview));
}

std::string state_text(World& w) {
  return w.one<std::string>(
      "SELECT concat_ws('|', seed->>'arc', digests->>'00000000-0000-0000-0000-0000000000b1', "
      "seed_version, claimed_at IS NULL, last_run_at IS NOT NULL) FROM engine.world_states");
}

} // namespace

TEST_CASE("world::parse_director_output") {
  const std::string clean = std::format(
      R"({{"seed":{{"arc":"x"}},"personas":[{{"instance_id":"{}","digest":"d","script_fragments":["f1","f2"]}}]}})",
      kAria);
  const auto out = take(world::parse_director_output(clean));
  REQUIRE(out.personas.size() == 1);
  CHECK(out.personas[0].instance_id == id(kAria));
  CHECK(out.personas[0].script_fragments == std::vector<std::string>{"f1", "f2"});
  CHECK(out.seed == Value::parse(R"({"arc":"x"})"));
  CHECK(out.posts.empty());

  const auto parses = [](std::string_view raw) {
    return world::parse_director_output(raw).has_value();
  };
  // Fenced, with prose around it, or with a key nobody asked for.
  CHECK(parses("好的：\n```json\n" + clean + "\n```"));
  CHECK(parses("这是本轮：" + clean + " 请查收 {}"));
  CHECK(parses(R"({"seed":null,"personas":[],"note":1})"));
  CHECK(parses(
      std::format(R"({{"seed":[],"personas":[{{"instance_id":"{}","digest":""}}]}})", kAria)));
  // Not JSON, a missing field, a wrong type or a bad id: nothing is taken of the round.
  CHECK_FALSE(parses("no json at all"));
  CHECK_FALSE(parses(R"({"personas":[]})"));
  CHECK_FALSE(parses(R"({"seed":{}})"));
  CHECK_FALSE(parses(R"({"seed":{},"personas":{}})"));
  CHECK_FALSE(parses(R"({"seed":{},"personas":[{"instance_id":"aria","digest":"d"}]})"));
  CHECK_FALSE(parses(std::format(R"({{"seed":{{}},"personas":[{{"instance_id":"{}"}}]}})", kAria)));
  CHECK_FALSE(parses(std::format(
      R"({{"seed":{{}},"personas":[{{"instance_id":"{}","digest":"d","script_fragments":null}}]}})",
      kAria)));
  CHECK_FALSE(parses(R"({"seed":{},"personas":[],"posts":null})"));
  // The first block decides, not a later one.
  CHECK_FALSE(parses("{} " + clean));
}

TEST_CASE("world::the_worldview_sentence_has_three_wordings") {
  const auto pick = [](bool worldview, bool carries) {
    return world::worldview_sentence(worldview, carries, "甲。", "；乙。", "丙。");
  };
  CHECK(pick(true, false) == "甲。");
  CHECK(pick(true, true) == "甲；乙。");
  CHECK(pick(false, false) == "丙。");
  CHECK(pick(false, true) == "丙。");
}

TEST_CASE("world::worldview_hash") {
  CHECK(world::worldview_sha256_hex("a") ==
        "ca978112ca1bbdcafac231b39a23dc4da786eff8147c4e72b9807785afee48bb");
  CHECK(world::worldview_sha256_hex("") ==
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

TEST_CASE("world::payload_under_a_worldview") {
  const std::string p = payload_of(
      {
          entry("Aria", R"({"backstory":"咖啡店店主"})"),
          entry("Mio", R"({"setting":"nowhere","lucky":true})", kRin),
      },
      "现代都市");
  const Value data = Value::parse(std::format(
      R"({{"worldview":"现代都市","previous_seed":{{"arc":"opening"}},"personas":[
           {{"instance_id":"{}","name":"Aria","personality":null,"profile":{{"backstory":"咖啡店店主"}}}},
           {{"instance_id":"{}","name":"Mio","personality":null,"profile":{{"setting":"nowhere","lucky":true}}}}],
         "recent_user_memories":["用户喜欢旅行"]}})",
      kAria, kRin));
  CHECK(p == std::format("延续这个世界：在 previous_seed "
                         "的基础上推演关系发展，并生成当期剧本。\n\n{}\n\n{}",
                         data.dump(2), kRules));

  // A card that names a world carries it, and the worldview wins over it.
  const std::string with_worlds = payload_of(
      {
          entry("Aria", "{}"),
          entry("Mio", R"({"setting":"modern"})"),
          entry("Rin", R"({"setting":["shang","nowhere","unclothed"]})"),
      },
      "现代都市");
  const Value personas = data_of(with_worlds)["personas"];
  CHECK_FALSE(personas[0].contains("world"));
  CHECK(personas[1]["world"] == "现代");
  CHECK(personas[2]["world"] == "酒池肉林的商朝 + 没有衣服存在的纪元");
  CHECK(with_worlds.ends_with(
      cat(kRules.substr(0, kRules.size() - 3),
          "；角色自带的 world 是她出身的世界，与 worldview 冲突时以 worldview 为准。")));
}

TEST_CASE("world::payload_without_a_worldview_reads_the_cards") {
  const std::string_view head = kRules.substr(0, kRules.find("5) "));
  for (const std::string_view art : {"{}", R"({"setting":"fantasy"})"}) {
    const std::string p = payload_of({entry("Aria", art)}, std::nullopt);
    CHECK(!p.contains("worldview"));
    CHECK(p.ends_with("\n\n" + cat(head, kRule5ByCard)));
  }
}

TEST_CASE("world::payload_of_a_first_round_and_its_extra_rules") {
  world::DirectorInputs in = inputs_of({entry("Aria", "{}"), entry("Rin", "{}", kRin)}, "w");
  in.seed = Value::object();
  const std::string plain = director_user_payload(in);
  CHECK(plain.starts_with(
      "初始化这个世界：根据下列角色设定推演他们之间的初始关系（seed），并生成当期剧本。\n\n"));
  CHECK(data_of(plain)["previous_seed"].is_null());
  CHECK(plain.ends_with(kRules));
  CHECK_FALSE(plain.contains("recent_life"));
  CHECK_FALSE(plain.contains("current_background"));

  in.town = true;
  in.recent_life.emplace();
  (*in.recent_life)[id(kAria)] = {{"work", "定了开业日期"}};
  in.backgrounds[id(kRin)] = "住院（1 天前开始，约 3 天后结束）";
  const std::string full = director_user_payload(in);
  const Value personas = data_of(full)["personas"];
  CHECK(personas[0]["recent_life"] ==
        Value::parse(R"([{"category":"work","content":"定了开业日期"}])"));
  CHECK(personas[1]["recent_life"] == Value::array());
  CHECK_FALSE(personas[0].contains("current_background"));
  CHECK(personas[1]["current_background"] == "住院（1 天前开始，约 3 天后结束）");
  const std::string rules = full.substr(full.rfind("\n\n") + 2);
  CHECK(rules.starts_with(cat(kRules, "6) posts：为部分角色生成朋友圈式贴文")));
  CHECK(rules.contains("自然时刻）。7) 各角色的个人生活以其 recent_life 为准"));
  CHECK(rules.contains("仍绝不编造用户的言行。8) 带 current_background 的角色此刻处在该状态中"));
}

TEST_CASE("world::response_format") {
  const Value base = world::world_director_response_format(false);
  CHECK(base["type"] == "json_schema");
  CHECK(base["json_schema"]["name"] == "world_director_round");
  CHECK(base["json_schema"]["strict"] == false);
  CHECK(base["json_schema"]["schema"]["required"] == Value::parse(R"(["seed","personas"])"));
  CHECK_FALSE(base["json_schema"]["schema"]["properties"].contains("posts"));
  const Value town = world::world_director_response_format(true);
  CHECK(town["json_schema"]["schema"]["required"] ==
        Value::parse(R"(["seed","personas","posts"])"));
  CHECK(town["json_schema"]["schema"]["properties"]["posts"]["items"]["required"] ==
        Value::parse(R"(["instance_id","content","publish_at"])"));
}

TEST_CASE("world::posts_are_validated_and_clamped") {
  const core::Timestamp now = at("2026-12-01T12:00:00Z");
  const Value raw = Value::parse(std::format(
      R"([{{"instance_id":"{0}","content":" 去了海边 ","publish_at":"2026-12-01T22:00:00+08:00"}},
          {{"instance_id":"{0}","content":"远期计划","publish_at":"2026-12-09T00:00:00Z"}},
          {{"instance_id":"{0}","content":"旧闻","publish_at":"2026-12-01T07:00:00Z"}},
          {{"instance_id":"{1}","content":"x","publish_at":"2026-12-01T13:00:00Z"}},
          {{"instance_id":"{0}","content":"y","publish_at":"not-a-date"}},
          {{"instance_id":"{0}","content":"  ","publish_at":"2026-12-01T13:00:00Z"}},
          {{"instance_id":"{0}","content":"z"}},
          "post"])",
      kAria, kRin));
  const std::vector<Value> entries(raw.begin(), raw.end());
  const auto posts = world::validate_director_posts(entries, {id(kAria)}, now, 24, id(kOwner));
  REQUIRE(posts.size() == 3);
  CHECK(posts[0].content == "去了海边");
  CHECK(posts[0].scheduled_at == at("2026-12-01T14:00:00Z"));
  CHECK(posts[1].scheduled_at == at("2026-12-02T12:00:00Z"));
  CHECK(posts[2].scheduled_at == now);
}

TEST_CASE("world::a_round_is_stored", "[db]") {
  World w({
      answer_rule("fake/director",
                  answer(" W 在筹备开店 ", R"([" 下雨了 ","","2","3","4","5","6","7"])",
                         std::format(R"([{{"instance_id":"{}","content":"开业啦",
                                               "publish_at":"2026-01-01T00:00:00Z"}},7])",
                                     kAria))),
  });
  REQUIRE(round(w) == 1);
  CHECK(state_text(w) == "第一幕|W 在筹备开店|2|t|t");
  CHECK(w.one<std::string>("SELECT string_agg(content, ',' ORDER BY content COLLATE \"C\") "
                           "FROM engine.world_memories") == "2,3,4,5,6,下雨了");
  CHECK(w.one<std::string>("SELECT content FROM engine.world_posts WHERE scheduled_at > now() - "
                           "interval '1 minute'") == "开业啦");
  CHECK(w.one<std::string>("SELECT concat_ws('|', task, generation_id, model, session_id IS NULL) "
                           "FROM engine.llm_generations") ==
        "world_director|gen-fake/director|fake/director|t");
  CHECK(
      w.log().contains("WARN eros_engine_cpp::pipeline::world: world: fragments truncated owner=" +
                       std::string(kOwner) + " instance=" + std::string(kAria) + "\n"));
  CHECK(w.log().contains("world: malformed post entry dropped owner="));

  const Value request = w.requests().at(0)["body"];
  CHECK(request["user"] == world::WORLD_AUDIT_USER);
  CHECK(request["messages"][0]["content"] == "direct");
  // One embedding request holds every fragment.
  CHECK(w.requests().size() == 2);
  // Not due again before its interval is up.
  CHECK(round(w) == 0);
}

TEST_CASE("world::the_structured_output_follows_the_section", "[db]") {
  World w({answer_rule("fake/director", answer("d"))}, "", eros::server::config::Env(), R"(
[tasks.world_director]
model = "fake/director"
filter_prompt = "direct"
structured_output = true
)");
  REQUIRE(round(w) == 1);
  CHECK(w.requests().at(0)["body"]["response_format"] ==
        world::world_director_response_format(true));
}

TEST_CASE("world::a_new_worldview_resets", "[db]") {
  std::string zeros = "0";
  for (int i = 1; i < 512; ++i) {
    zeros += ",0";
  }
  World w({answer_rule("fake/director", answer("d"))},
          set_hash("旧世界观") +
              std::format("UPDATE engine.world_states SET seed = '{{\"arc\":\"旧剧情\"}}';"
                          "INSERT INTO engine.world_memories (owner_uid, instance_id, content, "
                          "embedding, script_date) VALUES ('{0}', '{1}', '旧世界片段', '[{2}]', "
                          "current_date);"
                          "INSERT INTO engine.persona_story_events (owner_uid, instance_id, "
                          "category, content, story_date) VALUES ('{0}', '{1}', 'work', "
                          "'旧时代的工作', current_date);",
                          kOwner, kAria, zeros));
  REQUIRE(round(w) == 1);
  const std::string p = w.payload(0);
  CHECK(p.starts_with("初始化这个世界"));
  CHECK(data_of(p)["worldview"] == "现代都市");
  CHECK_FALSE(p.contains("旧剧情"));
  // Stories are on, yet the old era's life does not reach the new one's first round.
  CHECK_FALSE(p.contains("recent_life"));
  CHECK(w.one<std::int64_t>("SELECT count(*) FROM engine.world_memories") == 0);
  CHECK(w.one<bool>("SELECT worldview_set_at > now() - interval '1 minute' FROM "
                    "engine.world_states"));
  CHECK(w.one<std::string>("SELECT worldview_hash FROM engine.world_states") ==
        world::worldview_sha256_hex("现代都市"));
}

TEST_CASE("world::an_owner_without_a_worldview_resets_only_on_its_text", "[db]") {
  World w({answer_rule("fake/director", answer("d"))},
          "DELETE FROM engine.world_worldviews; UPDATE engine.persona_genomes SET art_metadata = "
          "'{\"setting\": \"fantasy\"}' WHERE name = 'Aria';");
  // The first round is a reset, and stores the hash of no text.
  REQUIRE(round(w) == 1);
  CHECK(w.payload(0).starts_with("初始化这个世界"));
  CHECK_FALSE(data_of(w.payload(0)).contains("worldview"));
  CHECK(data_of(w.payload(0))["personas"][0]["world"] == "奇幻");
  const auto era = [&w] {
    return w.one<core::Timestamp>("SELECT worldview_set_at FROM engine.world_states");
  };
  const core::Timestamp first = era();
  // Neither a card's world nor the roster makes the owner due, or resets the round that comes.
  w.sql("UPDATE engine.persona_genomes SET art_metadata = '{\"setting\": [\"shang\", "
        "\"unclothed\"]}' WHERE name = 'Aria'; UPDATE engine.persona_instances SET status = "
        "'archived' WHERE id = '00000000-0000-0000-0000-0000000000b3';");
  REQUIRE(round(w) == 0);
  w.sql("UPDATE engine.world_states SET last_run_at = now() - interval '49 hours'");
  REQUIRE(round(w) == 1);
  CHECK(w.payload(1).starts_with("延续这个世界"));
  CHECK(data_of(w.payload(1))["previous_seed"]["arc"] == "第一幕");
  CHECK(data_of(w.payload(1))["personas"].size() == 1);
  CHECK(era() == first);
  // Writing the text, and deleting it, each make the owner due and reset once.
  w.sql(std::format("INSERT INTO engine.world_worldviews (owner_uid, content) VALUES ('{}', "
                    "'武侠江湖')",
                    kOwner));
  REQUIRE(round(w) == 1);
  CHECK(w.payload(2).starts_with("初始化这个世界"));
  const core::Timestamp second = era();
  CHECK(second > first);
  REQUIRE(round(w) == 0);
  w.sql("DELETE FROM engine.world_worldviews");
  REQUIRE(round(w) == 1);
  CHECK(w.payload(3).starts_with("初始化这个世界"));
  CHECK(era() > second);
  REQUIRE(round(w) == 0);
}

TEST_CASE("world::a_failed_round_writes_nothing_and_gives_the_claim_back", "[db]") {
  const auto fails = [](const std::vector<Value>& rules, std::string_view why) {
    World w(rules);
    REQUIRE(round(w) == 0);
    CHECK(state_text(w) == "1|t|f");
    CHECK(w.one<std::int64_t>("SELECT count(*) FROM engine.world_memories") == 0);
    INFO(w.log());
    CHECK(w.log().contains(std::format(
        "WARN eros_engine_cpp::pipeline::world: world: director round failed: {}", why)));
    CHECK(w.log().contains(" owner=" + std::string(kOwner) + "\n"));
  };
  fails({answer_rule("fake/director", "这不是 JSON")},
        "world_director output did not parse owner=");
  // Every fragment gone with its embedding.
  fails(
      {
          answer_rule("fake/director", answer("d", R"(["f"])")),
          Value::parse(R"({"match":{"path":"/v1/embeddings"},"times":100,"respond":
                         {"openrouter_error":{"status":500,"code":500,"message":"down"}}})"),
      },
      "embed_documents failed: ");
  fails(
      {
          Value::parse(R"({"match":{"model":"fake/director"},"times":100,"respond":
                         {"openrouter_error":{"status":400,"code":400,"message":"no"}}})"),
      },
      "world_director LLM call failed: ");
}

TEST_CASE("world::an_empty_roster_is_marked_as_run", "[db]") {
  World w({}, "UPDATE engine.persona_instances SET status = 'archived';");
  CHECK(round(w) == 1);
  CHECK(state_text(w) == "1|t|t");
  CHECK(w.requests().empty());
}

TEST_CASE("world::the_roster_is_capped", "[db]") {
  World w(
      {answer_rule("fake/director", answer("d"))},
      std::format("INSERT INTO engine.persona_genomes (name, system_prompt) SELECT 'G' || n, 'p' "
                  "FROM generate_series(1, 7) n; INSERT INTO engine.persona_instances "
                  "(genome_id, owner_uid, created_at) SELECT id, '{}', now() + interval '1 "
                  "minute' FROM engine.persona_genomes WHERE name LIKE 'G%';",
                  kOwner));
  REQUIRE(round(w) == 1);
  CHECK(data_of(w.payload(0))["personas"].size() == world::WORLD_ROSTER_CAP);
  CHECK(w.log().contains("world: roster truncated owner=" + std::string(kOwner) + " cap=8\n"));
}

TEST_CASE("world::the_switches_win_over_the_enrollment", "[db]") {
  const std::string sql =
      set_hash("现代都市") +
      std::format("INSERT INTO engine.persona_story_events (owner_uid, instance_id, category, "
                  "content, story_date) VALUES ('{}', '{}', 'work', '刚拿到新工作的offer', "
                  "current_date);",
                  kOwner, kAria);
  const std::string reply = answer(
      "d", "[]",
      std::format(
          R"([{{"instance_id":"{}","content":"开业啦","publish_at":"2026-01-01T00:00:00Z"}}])",
          kAria));
  World on({answer_rule("fake/director", reply)}, sql);
  REQUIRE(round(on) == 1);
  CHECK(data_of(on.payload(0))["personas"][0]["recent_life"][0]["content"] ==
        "刚拿到新工作的offer");
  CHECK(on.payload(0).contains("6) posts"));
  CHECK(on.one<std::int64_t>("SELECT count(*) FROM engine.world_posts") == 1);

  eros::server::config::Env env;
  env.world.town_disabled = true;
  env.world.stories_disabled = true;
  World off({answer_rule("fake/director", reply)}, sql, env);
  REQUIRE(round(off) == 1);
  CHECK_FALSE(off.payload(0).contains("recent_life"));
  CHECK_FALSE(off.payload(0).contains("6) posts"));
  CHECK(off.one<std::int64_t>("SELECT count(*) FROM engine.world_posts") == 0);
}

TEST_CASE("world::a_background_under_way_reaches_the_payload", "[db]") {
  World w(
      {answer_rule("fake/director", answer("d"))},
      std::format("INSERT INTO engine.persona_events (instance_id, session_id, event_key, kind, "
                  "started_at, ends_at) VALUES ('{}', '00000000-0000-0000-0000-0000000000d1', "
                  "'k', 'business_trip', now() - interval '49 hours', now() + interval '47 "
                  "hours 30 minutes');",
                  kAria));
  REQUIRE(round(w) == 1);
  const Value personas = data_of(w.payload(0))["personas"];
  CHECK(personas[0]["current_background"].get<std::string>().starts_with("出差（2 天前开始，"));
  CHECK_FALSE(personas[1].contains("current_background"));
}

TEST_CASE("world::a_claim_lost_while_the_model_answers", "[db]") {
  using std::chrono::milliseconds;
  World w({answer_rule("fake/director", answer("d"), milliseconds(700))});
  const auto resolved = take(w.state().model_config->resolve_world_director());
  std::optional<core::Timestamp> theirs;
  const auto done = w.run_while_answering(world::run_round(w.state(), resolved), [&] {
    // The call holds no connection.
    w.run_until([&] { return w.pool().num_idle() == w.pool().size(); });
    // The claim goes stale, and a second director takes the owner.
    w.sql("UPDATE engine.world_states SET claimed_at = claimed_at - interval '31 minutes'");
    const auto claimed =
        w.run(repo::claim_due(w.pool(), std::chrono::hours(24), std::chrono::seconds(1800), 5,
                              world::worldview_sha256_hex("")));
    REQUIRE(claimed.has_value());
    REQUIRE(claimed->size() == 1);
    theirs = std::get<1>(claimed->front());
  });
  REQUIRE(done.has_value());
  CHECK(*done == 0);
  // Nothing of the first director's round is stored, and the second still holds the owner.
  CHECK(state_text(w) == "1|f|f");
  CHECK(w.one<core::Timestamp>("SELECT claimed_at FROM engine.world_states") == take(theirs));
  CHECK(w.log().contains("world: director round failed: persist_round failed: "));
  CHECK_FALSE(w.log().contains("release_claim failed"));

  const auto second = w.run(world::direct_world(w.state(), resolved, id(kOwner), take(theirs)));
  CHECK(second.has_value());
  CHECK(state_text(w) == "第一幕|d|2|t|t");
}

TEST_CASE("world::a_worldview_changed_while_the_model_answers", "[db]") {
  World w({answer_rule("fake/director", answer("d"), std::chrono::milliseconds(700))});
  const auto resolved = take(w.state().model_config->resolve_world_director());
  const auto done = w.run_while_answering(world::run_round(w.state(), resolved), [&] {
    w.sql("UPDATE engine.world_worldviews SET content = '武侠江湖', updated_at = now()");
  });
  REQUIRE(done.has_value());
  CHECK(*done == 0);
  CHECK(state_text(w) == "1|t|f");
  // The owner is due at once, under the new text.
  CHECK(round(w) == 1);
  CHECK(data_of(w.payload(1))["worldview"] == "武侠江湖");
}

TEST_CASE("world::the_sweeper_says_why_it_is_off", "[db]") {
  using eros::server::testing::kWorldModels;
  eros::server::config::Env env;
  env.world.tick = eros::server::config::Seconds{0};
  // What it logged last.
  const auto last = [](const eros::server::config::Env& e, std::string_view models) {
    World w({}, "", e, models);
    world::start_sweeper(w.io().get_executor(), w.state());
    const std::string log = w.log();
    const std::size_t from = log.rfind("world: ");
    return log.substr(from + 7, log.size() - from - 8);
  };
  CHECK(last(env, kWorldModels) == "world sweeper disabled (WORLD_TICK_SECS=0)");
  CHECK(last(env, "") == "world_director not configured — world sweeper inert");
  env.world.disabled = true;
  CHECK(last(env, "") == "world sweeper disabled (WORLD_DISABLED)");
}

TEST_CASE("world::the_sweeper_runs_both_halves_at_once", "[db]") {
  World w({
      answer_rule("fake/director", answer("d")),
      answer_rule("fake/stories", R"({"insight":{"city":"上海"},"digest":"近况"})"),
  });
  world::start_sweeper(w.io().get_executor(), w.state());
  w.run_until([&w] {
    return w.log().contains("world: story rounds completed processed=1\n") ||
           w.log().contains("failed");
  });
  INFO(w.log());
  CHECK(w.log().contains("INFO eros_engine_cpp::pipeline::world: world sweeper starting "
                         "tick_interval=300s interval_hours=24 retention_days="));
  CHECK(w.log().contains("world: director rounds completed processed=1\n"));
  CHECK(state_text(w) == "第一幕|d|2|t|t");
  CHECK(w.one<std::string>("SELECT city FROM engine.persona_story_insights WHERE city IS NOT "
                           "NULL") == "上海");
}
