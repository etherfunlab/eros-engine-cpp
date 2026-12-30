// SPDX-License-Identifier: MIT
// The stories director: its payload and answer, and its rounds over a migrated database and the
// fake provider.
#include "pipeline/story.hpp"
#include "pipeline/world.hpp"
#include "support/repo_test.hpp"
#include "support/world_app.hpp"

#include "eros/core/events.hpp"
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/story.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace core = eros::core;
namespace repo = eros::store::repo::story;
namespace story = eros::server::pipeline::story;
using core::Duration;
using core::EventKind;
using core::Value;
using eros::server::testing::answer_rule;
using eros::server::testing::data_of;
using eros::server::testing::kAria;
using eros::server::testing::kOwner;
using eros::server::testing::take;
using eros::server::testing::World;
using eros::store::testing::at;
using eros::store::testing::id;

// The rules under a custom worldview, as one line.
constexpr std::string_view kRules =
    "规则：1) "
    "用户在场：感情线应当包含用户，但用户的言行只能取自聊天记录，绝不编造用户做过的事或说过的话。2)"
    " "
    "关系定性以聊天记录为准（例：用户明确告白且角色答应，才能视为情侣）；亲密度数值仅供参考。3) "
    "insight 是人生底座：只输出固定 schema 中的栏位，不要新增/改名。首轮先把 backstory "
    "烤入再丰富；backstory 是 canon，不可与之冲突。每轮输出更新后的完整 insight（全量替换）。4) "
    "经历类内容用相对时间（n年前/n个月前/n天前）和人生阶段（x岁时、上大学时）记录；每轮根据 "
    "current_time 刷新相对时间表述。5) "
    "events：当期发生的具体生活事件（工作进展、感情进展、生活进展等，类目见系统指示），每条一句、自"
    "成一体、适合单独召回；避免与近期事件重复。6) digest：1-2 句该角色当前人生近况。7) "
    "一切生活设定（职业、居所、日常事件）必须发生在 worldview "
    "描述的世界观内，不得引入与其冲突的元素。8) life_events 与 life_choices "
    "是引擎记录的、已经发生的事：不得改写、否认或挪动时间，也不得与 told / asked "
    "的讲述原文矛盾；可以作为 events 与 insight 的素材展开（例：刚分手之后更新 "
    "romance_history；告白、求婚或分手之后更新 user_relationship）。current_background "
    "是角色此刻所处的状态，会按 when 结束：digest 与 insight "
    "不得与它矛盾；写到它时写成有终点的事（这几天在外地出差），不要写成长期状态。9) "
    "affinity_reference.relationship_status "
    "是引擎记录的关系状态（none=引擎尚未记录，以聊天记录为准，dating=交往中，partner=伙伴，peer=同"
    "事，fwb=伙伴也是情人，situationship=同事私下交往，engaged=已订婚，ex=前任），affinity_"
    "reference.cold_war=true 表示两人正在冷战：user_relationship 不得与之矛盾。";

core::Timestamp now() { return at("2026-10-23T08:00:00Z"); }

repo::StoryPersona persona_in(std::string_view art) {
  return {.name = "Aria", .tip_personality = "温柔", .art_metadata = Value::parse(art)};
}

repo::StoryInsightRow row_of(bool run_before) {
  repo::StoryInsightRow row;
  row.insight_version = 1;
  if (run_before) {
    row.insight.city = "上海";
    row.digest = "近况";
    row.last_run_at = now();
  }
  return row;
}

std::string payload_with(const story::StoryEvidence& evidence) {
  return story::story_user_payload(now(), persona_in("{}"), row_of(true), evidence, "现代都市");
}

repo::StoryLifeEvent life(EventKind kind, core::Timestamp start, core::Timestamp end,
                          std::optional<std::string> told = std::nullopt) {
  return {
      .event =
          {
              .id = {},
              .kind = kind,
              .session_id = std::nullopt,
              .started_at = start,
              .ends_at = end,
              .message_id = std::nullopt,
              .text = std::nullopt,
              .fkk = false,
          },
      .told = std::move(told),
  };
}

repo::StoryLifeChoice choice(std::string_view kind, std::string_view status, std::int64_t hours,
                             std::optional<std::int64_t> separation = std::nullopt) {
  return {
      .choice =
          {
              .id = {},
              .session_id = {},
              .kind = std::string(kind),
              .status = std::string(status),
              .tier_gap = std::nullopt,
              .asked_at = now() - Duration::hours(hours),
              .resolved_at = std::nullopt,
              .message_id = std::nullopt,
              .event_id = std::nullopt,
          },
      .asked = std::nullopt,
      .separation_hours = separation,
  };
}

std::size_t scan(World& w) {
  const auto resolved = take(w.state().model_config->resolve_world_stories_director());
  const auto done = w.run(story::run_stories_scan(w.state(), resolved));
  REQUIRE(done.has_value());
  return *done;
}

std::string story_text(World& w) {
  return w.one<std::string>(std::format(
      "SELECT concat_ws('|', occupation, digest, insight_version, claimed_at IS NULL, last_run_at "
      "IS NOT NULL) FROM engine.persona_story_insights WHERE instance_id = '{}'",
      kAria));
}

constexpr std::string_view kLife =
    R"({"insight":{"occupation":"店主","shoe_size":38,"hobby":"x"},"digest":" 开店倒计时 ",
        "events":[{"category":" work ","content":" 定了日期 "},{"category":"life","content":" "}]})";

} // namespace

TEST_CASE("story::schema_names_every_column") {
  for (const std::string_view field : repo::STORY_INSIGHT_FIELDS) {
    CHECK(story::PERSONA_STORY_INSIGHTS_SCHEMA.contains(std::format("\"{}\"", field)));
  }
}

TEST_CASE("story::payload_of_a_life_not_begun") {
  for (const std::string_view art : {
           R"({"backstory":"咖啡店店主"})",
           R"({"setting":"nowhere","funny":true})",
           R"({"setting":["nowhere",3]})",
       }) {
    const Value data = Value::parse(std::format(
        R"({{"current_time":"2026-10-23T08:00:00+00:00","worldview":"现代都市",
             "persona":{{"name":"Aria","personality":"温柔","profile":{}}},
             "current_insight":null,"current_digest":null,"recent_events":[],
             "affinity_reference":null,"recent_chat":[],"life_events":[],
             "current_background":null,"life_choices":[]}})",
        art));
    CHECK(story::story_user_payload(now(), persona_in(art), row_of(false), {}, "现代都市") ==
          std::format("初始化这个角色的人生：先把 backstory 烤入 insight "
                      "底座，再补足其余栏位的丰富度，并生成当期 events。\n\n{}\n\n{}\n{}",
                      data.dump(2), story::PERSONA_STORY_INSIGHTS_SCHEMA, kRules));
  }
}

TEST_CASE("story::payload_of_a_life_under_way") {
  story::StoryEvidence evidence;
  evidence.recent_events = {{"work", "上周修好了咖啡机"}};
  evidence.chat = {{"最近好吗", "在忙开店"}};
  evidence.affinity = repo::StoryAffinity{
      .warmth = 0.5,
      .trust = 0.5,
      .intrigue = 0.5,
      .intimacy = 0.5,
      .patience = 0.5,
      .tension = 0.5,
      .bond = 0.5,
      .chemistry = 0.5,
      .relationship_status = "dating",
      .cold_war = true,
  };
  const std::string p = payload_with(evidence);
  CHECK(p.starts_with("延续这个角色的人生：在现有 insight 与近期 events "
                      "的基础上推进生活，输出更新后的完整 insight 与当期 events。\n\n"));
  const Value d = data_of(p);
  CHECK(d["current_digest"] == "近况");
  // Every field of the life base is written, `null` or empty when it says nothing.
  CHECK(d["current_insight"]["city"] == "上海");
  CHECK(d["current_insight"].size() == repo::STORY_INSIGHT_FIELDS.size());
  CHECK(d["current_insight"]["occupation"].is_null());
  CHECK(d["current_insight"]["interests"] == Value::array());
  CHECK(d["recent_events"] ==
        Value::parse(R"([{"category":"work","content":"上周修好了咖啡机"}])"));
  CHECK(d["recent_chat"] == Value::parse(R"([{"用户":"最近好吗","角色":"在忙开店"}])"));
  CHECK(d["affinity_reference"]["relationship_status"] == "dating");
  CHECK(d["affinity_reference"]["cold_war"] == true);
  CHECK(d["affinity_reference"]["warmth"] == 0.5);
  CHECK(d["affinity_reference"].size() == 12);
}

TEST_CASE("story::payload_carries_the_personas_world") {
  const std::string_view before = kRules.substr(0, kRules.find("7) "));
  const std::string_view tail = kRules.substr(kRules.find("8) "));
  const auto payload = [](std::string_view art, const std::optional<std::string>& worldview) {
    return story::story_user_payload(now(), persona_in(art), row_of(false), story::StoryEvidence(),
                                     worldview);
  };
  const std::string both = payload(R"({"setting":["shang","unclothed"]})", "古代宫廷");
  CHECK(data_of(both)["persona"]["world"] == "酒池肉林的商朝 + 没有衣服存在的纪元");
  CHECK(both.contains(std::format(
      "描述的世界观内，不得引入与其冲突的元素；persona 的 world 是她出身的世界，与 worldview "
      "冲突时以 worldview 为准。{}",
      tail)));
  for (const std::string_view art : {R"({"setting":"modern"})", "{}"}) {
    const std::string by_card = payload(art, std::nullopt);
    CHECK(!by_card.contains("worldview"));
    CHECK(data_of(by_card)["persona"].contains("world") == (art != "{}"));
    CHECK(by_card.ends_with(std::format(
        "{}7) 一切生活设定（职业、居所、日常事件）必须发生在 persona 的 world 里，没有 world "
        "就发生在现代，不得引入与其冲突的元素。{}",
        before, tail)));
  }
}

TEST_CASE("story::payload_carries_her_events") {
  const auto m = Duration::minutes;
  const auto h = Duration::hours;
  const auto d = Duration::days;
  story::StoryEvidence evidence;
  evidence.life_events = {
      life(EventKind::Reading, now() - m(30), now() + h(2), "在看小说"),
      life(EventKind::Period, now() - h(5), now() + d(2)),
      life(EventKind::LongTrip, now() - d(2), now() + d(3), "我去云南了"),
      life(EventKind::Asleep, now() - d(3), now() - d(3) + h(6)),
      life(EventKind::PregnancyScare, now() - d(4), now() - d(4) + h(1), "我验出两条杠"),
  };
  Value data = data_of(payload_with(evidence));
  const Value events = data["life_events"];
  REQUIRE(events.size() == 5);
  CHECK(events[0]["label"] == "在看书");
  CHECK(events[0]["when"] == "不到 1 小时前开始，约 2 小时后结束");
  CHECK_FALSE(events[0].contains("outcome"));
  CHECK(events[1]["label"] == "月经中");
  CHECK(events[2]["category"] == "trip");
  CHECK(events[3]["when"] == "3 天前开始，持续 6 小时");
  CHECK_FALSE(events[3].contains("told"));
  CHECK(events[4]["outcome"] == "虚惊一场");
  // Neither the book nor her period is the background.
  CHECK(data["current_background"] == events[2]);
  evidence.life_events.erase(evidence.life_events.begin() + 2);
  data = data_of(payload_with(evidence));
  CHECK(data["current_background"].is_null());
}

TEST_CASE("story::life_choices_read_as_their_own_kind") {
  using Row = std::array<std::string_view, 5>;
  for (const Row& row : {
           Row{
               "ask_for_space",
               "角色提出想先分开一阵子",
               "用户同意了，两人说好暂时分开",
               "用户不同意分开",
               "用户没有回应这个请求，接着说了别的，两人为此闹得不愉快",
           },
           Row{
               "confess",
               "角色向用户告白",
               "用户答应了告白",
               "用户拒绝了告白",
               "用户没有正面回应告白，接着说了别的",
           },
           Row{
               "partner_up",
               "角色提出和用户结成伙伴",
               "用户答应了，两人成了伙伴",
               "用户没有答应，两人只是同事",
               "用户没有正面回应，接着说了别的",
           },
           Row{
               "propose",
               "角色向用户求婚",
               "用户答应了，两人订婚了",
               "用户拒绝了求婚",
               "用户没有正面回应求婚，接着说了别的",
           },
           Row{
               "break_up",
               "角色提出分手",
               "用户同意了，两人分手了",
               "用户不同意分手，两人还在冷战",
               "用户没有正面回应，接着说了别的",
           },
       }) {
    const auto outcome = [&row](std::string_view status, std::int64_t hours) {
      const Value value = take(story::life_choice_value(choice(row[0], status, hours), now()));
      CHECK(value["label"] == std::string(row[1]));
      return value["outcome"].get<std::string>();
    };
    CHECK(outcome("accepted", 2) == row[2]);
    CHECK(outcome("declined", 2) == row[3]);
    CHECK(outcome("ignored", 2) == row[4]);
    CHECK(outcome("pending", 2) == "还在等用户答复");
    CHECK(outcome("pending", 30) == "用户一直没有答复，这件事不了了之");
  }
  repo::StoryLifeChoice space = choice("ask_for_space", "accepted", 120, 12);
  space.asked = "我们先分开一阵子好吗";
  CHECK(take(story::life_choice_value(space, now())) ==
        Value::parse(R"({"label":"角色提出想先分开一阵子","when":"5 天前",
                         "outcome":"用户同意了，两人说好暂时分开 12 小时",
                         "asked":"我们先分开一阵子好吗"})"));
  CHECK_FALSE(story::life_choice_value(choice("sleep_together", "declined", 2), now()).has_value());
  CHECK_FALSE(story::life_choice_value(choice("confess", "lost", 2), now()).has_value());
}

TEST_CASE("story::parse_story_output") {
  const auto out = take(story::parse_story_output(kLife));
  CHECK(out.insight.occupation == "店主");
  CHECK(out.events.size() == 2);
  const auto parses = [](std::string_view raw) {
    return story::parse_story_output(raw).has_value();
  };
  CHECK(parses("好的：\n```json\n" + std::string(kLife) + "\n```"));
  CHECK(parses(R"({"insight":{},"digest":""})"));
  CHECK(parses(R"({"insight":{"city":null},"digest":"d","events":[],"mood":"x"})"));
  // Not JSON, a missing field, or a wrong type anywhere: nothing is taken of the round.
  CHECK_FALSE(parses("nope"));
  CHECK_FALSE(parses(R"({"digest":"d"})"));
  CHECK_FALSE(parses(R"({"insight":{}})"));
  CHECK_FALSE(parses(R"({"insight":{"city":3},"digest":"d"})"));
  CHECK_FALSE(parses(R"({"insight":{"interests":"茶"},"digest":"d"})"));
  CHECK_FALSE(parses(R"({"insight":"店主","digest":"d"})"));
  CHECK_FALSE(parses(R"({"insight":{},"digest":"d","events":["x"]})"));
  CHECK_FALSE(parses(R"({"insight":{},"digest":"d","events":null})"));
}

TEST_CASE("story::cap_events") {
  std::vector<story::StoryEventOut> events;
  events.push_back({.category = "life", .content = "  "});
  for (int i = 0; i < 10; ++i) {
    events.push_back({.category = " life ", .content = std::format(" e{} ", i)});
  }
  const auto capped = story::cap_events(std::move(events), {});
  REQUIRE(capped.size() == story::STORY_EVENTS_CAP);
  CHECK(capped[0] == story::StoryEventOut{.category = "life", .content = "e0"});
}

TEST_CASE("story::response_format") {
  const Value format = story::story_response_format();
  CHECK(format["type"] == "json_schema");
  CHECK(format["json_schema"]["name"] == "world_stories_round");
  CHECK(format["json_schema"]["strict"] == false);
  CHECK(format["json_schema"]["schema"]["required"] ==
        Value::parse(R"(["insight","digest","events"])"));
  CHECK(story::STORY_AUDIT_USER != eros::server::pipeline::world::WORLD_AUDIT_USER);
}

TEST_CASE("story::a_round_is_stored", "[db]") {
  World w({answer_rule("fake/stories", kLife)});
  REQUIRE(scan(w) == 1);
  CHECK(story_text(w) == "店主|开店倒计时|2|t|t");
  CHECK(w.one<std::string>("SELECT concat_ws('|', category, content) FROM "
                           "engine.persona_story_events") == "work|定了日期");
  CHECK(w.one<std::int64_t>("SELECT count(*) FROM engine.persona_story_memories") == 1);
  CHECK(w.one<std::string>("SELECT concat_ws('|', task, generation_id, session_id IS NULL) FROM "
                           "engine.llm_generations") ==
        "world_stories_director|gen-fake/stories|t");
  CHECK(w.log().contains("WARN eros_engine_cpp::pipeline::story: story: unknown insight keys "
                         "dropped unknown=[\"hobby\", \"shoe_size\"]\n"));
  const Value request = w.requests().at(0)["body"];
  CHECK(request["user"] == story::STORY_AUDIT_USER);
  CHECK(request["messages"][0]["content"] == "live");
  CHECK(w.payload(0).starts_with("初始化这个角色的人生"));
  CHECK(data_of(w.payload(0))["worldview"] == "现代都市");
  // Not due again before the interval is up; then the life goes on from what was stored.
  REQUIRE(scan(w) == 0);
  w.sql("UPDATE engine.persona_story_insights SET last_run_at = now() - interval '10 days'");
  REQUIRE(scan(w) == 1);
  const std::string next = w.payload(2);
  CHECK(next.starts_with("延续这个角色的人生"));
  CHECK(data_of(next)["current_insight"]["occupation"] == "店主");
  CHECK(data_of(next)["recent_events"][0]["content"] == "定了日期");
}

TEST_CASE("story::an_owner_without_a_worldview_is_storied", "[db]") {
  World w({answer_rule("fake/stories", R"({"insight":{},"digest":"d"})")},
          "DELETE FROM engine.world_worldviews; UPDATE engine.persona_genomes SET art_metadata = "
          "'{\"setting\": [\"fantasy\", \"dream\"]}';");
  REQUIRE(scan(w) == 1);
  const Value data = data_of(w.payload(0));
  CHECK_FALSE(data.contains("worldview"));
  CHECK(data["persona"]["world"] == "奇幻 + 梦境，什么都可能发生");
  // Without an event there is nothing to embed.
  CHECK(w.requests().size() == 1);
}

TEST_CASE("story::a_failed_round_writes_nothing_and_gives_the_claim_back", "[db]") {
  World w({answer_rule("fake/stories", R"({"insight":{"city":3},"digest":"d"})")});
  REQUIRE(scan(w) == 0);
  CHECK(story_text(w) == "|1|t|f");
  CHECK(w.log().contains(std::format(
      "WARN eros_engine_cpp::pipeline::story: story: round failed: world_stories_director output "
      "did not parse owner={} instance={}\n",
      kOwner, kAria)));
}

TEST_CASE("story::a_persona_gone_after_the_claim_is_marked_as_run", "[db]") {
  World w({});
  const auto resolved = take(w.state().model_config->resolve_world_stories_director());
  REQUIRE(w.run(repo::ensure_insight_rows(w.pool(), 8)).has_value());
  w.sql("UPDATE engine.persona_story_insights SET claimed_at = '2026-12-01T00:00:00Z'; UPDATE "
        "engine.persona_instances SET genome_id = NULL, byoc_key = decode(repeat('00', 32), 'hex') "
        "WHERE id = "
        "'00000000-0000-0000-0000-0000000000b1';");
  const auto done = w.run(
      story::direct_story(w.state(), resolved, id(kAria), id(kOwner), at("2026-12-01T00:00:00Z")));
  CHECK(done.has_value());
  CHECK(story_text(w) == "|1|t|t");
  CHECK(w.requests().empty());
}

TEST_CASE("story::a_claim_lost_while_the_model_answers", "[db]") {
  World w({answer_rule("fake/stories", kLife, std::chrono::milliseconds(700))});
  const auto resolved = take(w.state().model_config->resolve_world_stories_director());
  std::optional<core::Timestamp> theirs;
  const auto done = w.run_while_answering(story::run_stories_scan(w.state(), resolved), [&] {
    w.run_until([&] { return w.pool().num_idle() == w.pool().size(); });
    w.sql("UPDATE engine.persona_story_insights SET claimed_at = claimed_at - interval '31 "
          "minutes'");
    const auto claimed = w.run(repo::claim_due(
        w.pool(), std::chrono::hours(24), std::chrono::seconds(1800), std::chrono::hours(240), 8));
    REQUIRE(claimed.has_value());
    REQUIRE(claimed->size() == 1);
    theirs = std::get<2>(claimed->front());
  });
  REQUIRE(done.has_value());
  CHECK(*done == 0);
  CHECK(story_text(w) == "|1|f|f");
  CHECK(w.one<core::Timestamp>(std::format(
            "SELECT claimed_at FROM engine.persona_story_insights WHERE instance_id = '{}'",
            kAria)) == take(theirs));
  CHECK(w.one<std::int64_t>("SELECT count(*) FROM engine.persona_story_events") == 0);
  CHECK(w.log().contains("story: round failed: story persist_round failed: "));
}

TEST_CASE("story::her_events_and_asks_reach_the_payload_not_the_chat", "[db]") {
  World w({answer_rule("fake/stories", R"({"insight":{},"digest":"d"})")}, R"(
INSERT INTO engine.chat_messages (id, session_id, role, content, metadata, sent_at, assistant_action_type) VALUES
  ('00000000-0000-0000-0000-0000000000e1', '00000000-0000-0000-0000-0000000000d1', 'user', '在吗',
   '{}', now() - interval '30 minutes', NULL),
  ('00000000-0000-0000-0000-0000000000e2', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   '我刚到机场，要去外地出差一天', '{"proactive": "event"}', now() - interval '20 minutes', 'proactive'),
  ('00000000-0000-0000-0000-0000000000e3', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   '我们先分开一阵子好吗', '{"proactive": "life_choice"}', now() - interval '10 minutes', 'proactive');
INSERT INTO engine.persona_events
  (id, instance_id, session_id, event_key, kind, started_at, ends_at, message_id) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000b1',
   '00000000-0000-0000-0000-0000000000d1', 'day:test', 'business_trip',
   now() - interval '20 minutes', now() + interval '1 day',
   '00000000-0000-0000-0000-0000000000e2'),
  ('00000000-0000-0000-0000-0000000000f2', '00000000-0000-0000-0000-0000000000b1',
   '00000000-0000-0000-0000-0000000000d1', 'life_choice:test', 'taking_space',
   now() - interval '9 minutes', now() + interval '11 hours 51 minutes', NULL);
INSERT INTO engine.life_choices
  (session_id, kind, status, tier_gap, asked_at, resolved_at, message_id, event_id) VALUES
  ('00000000-0000-0000-0000-0000000000d1', 'ask_for_space', 'accepted', 2,
   now() - interval '10 minutes', now() - interval '9 minutes',
   '00000000-0000-0000-0000-0000000000e3', '00000000-0000-0000-0000-0000000000f2');
)");
  REQUIRE(scan(w) == 1);
  const Value data = data_of(w.payload(0));
  INFO(data.dump(2));
  REQUIRE(data["life_events"].size() == 2);
  CHECK(data["life_events"][0]["label"] == "说好暂时分开");
  CHECK(data["current_background"]["label"] == "出差");
  CHECK(data["current_background"]["told"] == "我刚到机场，要去外地出差一天");
  REQUIRE(data["life_choices"].size() == 1);
  CHECK(data["life_choices"][0]["outcome"] == "用户同意了，两人说好暂时分开 12 小时");
  CHECK(data["life_choices"][0]["asked"] == "我们先分开一阵子好吗");
  CHECK(data["recent_chat"] == Value::array());
}
