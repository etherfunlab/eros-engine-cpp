// SPDX-License-Identifier: MIT
// The scene director and the scene secretary: their payloads and answers, the chain of models each
// is asked down, and what reaches `chat_scene_events` and the scene state. The expectations are
// those of the test module of upstream's `pipeline/scene.rs`; what comes from its code alone is
// marked "Derived".
#include "pipeline/scene.hpp"
#include "prompt/prompt.hpp"
#include "support/prompt_fixtures.hpp"
#include "support/repo_test.hpp"
#include "support/side_call.hpp"

#include "eros/core/events.hpp"
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/repo/character_insight.hpp"
#include "eros/store/repo/scene_state.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace {

namespace core = eros::core;
namespace failure = eros::llm::failure;
namespace scene = eros::server::pipeline::scene;
using core::ActionResponse;
using core::Value;
using eros::server::prompt::NowContext;
using eros::server::testing::answers;
using eros::server::testing::fails;
using eros::server::testing::kSideInstance;
using eros::server::testing::kSideSession;
using eros::server::testing::SideCall;
using eros::server::testing::stalls;
using eros::server::testing::with_art;
using eros::store::repo::scene_state::OutfitWrite;
using eros::store::repo::scene_state::StoredPlace;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;
using scene::Direction;
using scene::TurnScene;
using std::chrono::milliseconds;
using std::chrono::seconds;

using Text = std::optional<std::string>;

constexpr std::string_view kMessage = "00000000-0000-0000-0000-0000000000e1";
constexpr std::string_view kNoon = "2026-12-03T12:00:00Z";

constexpr std::string_view kTasks = R"(
[tasks.pde_scene]
model = "d"
fallback = ["d2"]
retry_depth = 1
filter_prompt = "PLACE"
[tasks.scene_extraction]
model = "s"
fallback = ["s2"]
retry_depth = 1
filter_prompt = "NOTE"
)";

// The user message the turn answers, sent at noon.
std::string noon_message() {
  return std::format("INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) "
                     "VALUES ('{}', '{}', 'user', '我们去爬山吧', '{}');",
                     kMessage, kSideSession, kNoon);
}

// The wire name of every world, and what the scene line calls it.
constexpr auto kWorlds = std::to_array<std::pair<std::string_view, std::string_view>>({
    {"modern", "现代"},
    {"fantasy", "奇幻"},
    {"cyberpunk", "赛博朋克"},
    {"wasteland", "末日废土"},
    {"steampunk", "蒸汽朋克"},
    {"digital", "电子未来，人人都是活在数据里的数字生命"},
    {"monster_trainer", "精灵训练师"},
    {"ancient", "古代"},
    {"medieval", "中世纪"},
    {"renaissance", "文艺复兴"},
    {"age_of_discovery", "大航海时代"},
    {"industrial_revolution", "工业革命"},
    {"mmorpg", "网游里的冒险世界"},
    {"steppe", "草原上的游牧人家，逐水草而居"},
    {"ancient_rome", "古罗马"},
    {"ancient_greece", "古希腊"},
    {"ancient_egypt", "古埃及"},
    {"paleolithic", "旧石器时代"},
    {"shang", "酒池肉林的商朝"},
    {"space", "外星人与武士同在的宇宙时代"},
    {"communist_utopia", "共产主义大同世界"},
    {"dream", "梦境，什么都可能发生"},
    {"wartime_spy", "二战到冷战年代的特工世界"},
    {"unclothed", "没有衣服存在的纪元"},
    {"battle_maidens", "美斗士的大陆，斗士们不怕裸体"},
    {"wizard_school", "巫师与魔法学校的世界，魔法藏在寻常人看不见的地方"},
    {"technocracy", "理工至上，人人崇尚科学与数学，工程师与科学家说了算"},
    {"upheaval", "礼崩乐坏、新旧时代交替的动荡年代"},
    {"rebuilding", "战争刚结束、百废待兴的新时代"},
    {"alien_arrival", "外星文明的舰队正在驶来，人类活在倒计时里"},
    {"dawn_of_creation", "天地初开、万物刚被创造的时代"},
    {"drowned_world", "陆地全部沉没，人类在海上漂流求生"},
    {"uncanny_powers", "有人身怀奇异能力，在暗中对决的世界"},
    {"artists", "人人都是艺术家的世界"},
    {"philosophers", "人人都是哲学家的世界"},
    {"economists", "人人都是经济学家的世界"},
    {"dark_age", "文明衰落、蒙昧笼罩的黑暗时代"},
    {"eternal_night", "太阳不再升起的永夜"},
    {"eternal_day", "太阳永不落下的永昼"},
    {"frozen", "冰封的世界，人类在冰雪里求生"},
    {"rainforest", "雨林深处的部落生活"},
    {"harmony", "大同世界，天下为公，讲信修睦"},
    {"outbreak", "病毒爆发、丧尸横行的世界，人人都极爱干净"},
    {"survival_crisis", "人类濒临灭绝，繁衍被看得高于一切"},
    {
        "body_cult",
        "崇尚烟酒、草药与健身的城邦，人人自恋，乐于展示裸体，讲究妆容与体面，衣袍之下却是敞开的",
    },
    {"last_train", "末日后的废土上，全人类都活在一列不停的列车里"},
    {"boom_years", "经济腾飞的年代，人人爱钱，霓虹与 city pop 的都市"},
    {"arabian_nights", "《一千零一夜》里的哈里发黄金时代"},
    {"great_depression", "大萧条的年代，百业凋敝"},
    {"crime_city", "犯罪率高的城市，人人爱冒险，也爱偷东西"},
    {"beastfolk_town", "人与兽人混居的市井小城，日子邋遢散漫"},
    {"ninja_village", "忍者的隐里"},
    {"fairy_tale", "童话世界，公主、城堡与会说话的动物"},
    {"vikings", "维京海盗的时代"},
    {"vedic", "吠陀时代"},
    {"mesopotamia", "两河流域的美索不达米亚"},
    {"dinosaur_age", "恐龙横行的时代"},
    {
        "atlantis",
        "亚特兰蒂斯，人人耽于享受：泡汤、按摩、桑拿、美酒、烟草与药草，没有武器，爱穿漂亮"
        "衣服，爱照镜子",
    },
    {"slave_feudal", "奴隶制的封建社会，主人与奴隶界限分明"},
    {"silk_road", "西域丝绸之路上的驼队与绿洲城邦"},
    {"mesoamerica", "玛雅、阿兹特克的古文明城邦"},
    {"land_of_the_dead", "亡灵的国度，逝者在节日里与家人团聚"},
    {"atompunk", "原子朋克"},
    {"deep_space", "人类在太空航行与定居的时代：深空飞船、星际舰队与月球基地"},
    {"mecha_war", "人类驾驶巨型人形兵器迎击来敌的时代，从地球的要塞都市打到太空殖民地"},
    {"nature", "大自然里的乡野人家，靠耕种、放牧、渔猎与山林为生"},
    {"seaside", "海边与海岛的渔村，靠打渔与大海为生"},
    {"remote_island", "与世隔绝的小岛"},
    {"wild_west", "西部牛仔的年代"},
    {"police_state", "警察国家，处处有人盯着"},
    {"penguin_rule", "企鹅统治人类的世界"},
    {"time_currency", "时间就是货币的世界，寿命可以买卖"},
    {"drinkers", "人人爱喝酒、味觉灵敏的世界"},
    {"eros_first", "性爱至上的世界，人人把欢爱看作头等大事"},
    {"no_underwear", "没有人穿内衣的世界"},
    {"no_outerwear", "没有人穿外衣的世界，只穿内衣、泳装、浴袍、浴巾和性感睡衣"},
    {"leaf_clothes", "只能用树叶当衣服的世界"},
    {"no_firearms", "没有热兵器的世界"},
    {"always_raining", "雨下个不停的世界"},
    {"no_toilets", "没有厕所的世界"},
    {"undersea", "海底的水世界，人们生活在水下"},
    {"video_game", "电子游戏里的世界"},
});

class Scene : public SideCall {
public:
  explicit Scene(const std::vector<Value>& rules) : SideCall(rules, kTasks, noon_message()) {}

  scene::Directed direct(std::chrono::steady_clock::duration budget,
                         std::optional<StoredPlace> stored_place = std::nullopt) {
    const auto config = state().model_config->resolve_scene_director();
    return run(scene::direct(state(), must(config), persona("{}"), id(kSideSession),
                             {
                                 .current_state = "在逛街",
                                 .just_now = std::nullopt,
                                 .now = {.now = at(kNoon)},
                                 .action = "对方邀你一起爬山",
                                 .transcript = "对方：在吗",
                                 .latest = "我们去爬山吧",
                                 .stored_place = std::move(stored_place),
                             },
                             budget));
  }

  std::optional<TurnScene> settle(scene::Directed directed, ActionResponse response, bool starts) {
    const std::size_t failed = directed.failures.size();
    auto [turn_scene, failures] =
        scene::settle(io().get_executor(), state(), id(kSideInstance), id(kSideSession),
                      id(kMessage), std::move(directed), response, starts);
    CHECK(failures.size() == failed);
    return turn_scene;
  }

  void note(std::optional<StoredPlace> stored_place = std::nullopt) {
    const auto config = state().model_config->resolve_scene_secretary();
    run(scene::note(state(), must(config), persona(R"({"gender":"女"})"), id(kSideSession),
                    id(kMessage), std::move(stored_place), "和对方在爬山", "我们去爬山吧",
                    "我刚到山顶，风好大", NowContext{.now = at(kNoon)}, false));
  }

  // The rows of `role`, oldest first: status, scene, message, the numbers of failures, generation.
  std::string rows(std::string_view role) {
    return text(std::format(
        "SELECT COALESCE(string_agg(concat_ws('|', status, COALESCE('<' || scene || '>', '-'), "
        "message_id = '{}', COALESCE(jsonb_array_length(llm_attempts), 0), "
        "COALESCE(jsonb_array_length(gateway_errors), 0), COALESCE(generation_id, '-')), ' ' ORDER "
        "BY created_at, id), '') FROM engine.chat_scene_events WHERE role = '{}'",
        kMessage, role));
  }
  // `rows` of the director once there are `n`: its row is written in a task of its own.
  std::string director_rows(std::string_view n) {
    for (int i = 0; i < 200; ++i) {
      if (text("SELECT count(*)::text FROM engine.chat_scene_events") == n) {
        break;
      }
      std::this_thread::sleep_for(milliseconds(10));
    }
    return rows("director");
  }
  Value payload() {
    return Value::parse(text("SELECT payload::text FROM engine.chat_scene_events ORDER BY "
                             "created_at DESC, id DESC LIMIT 1"));
  }

  // Her place as a turn after noon reads it.
  Text place() {
    const auto before =
        run(scene::before(state(), id(kSideInstance), std::nullopt, at("2026-12-03T13:00:00Z")));
    return before.place ? Text(before.place->place) : std::nullopt;
  }
  void seed_place(std::string_view place, std::string_view when) {
    sql(std::format("INSERT INTO engine.chat_scene_state (instance_id, place, place_at, "
                    "place_turn_at) VALUES ('{}', '{}', '{}', '{}');",
                    kSideInstance, place, when, when));
  }
};

scene::Directed directed(std::optional<Direction> answer) {
  return {
      .request = {.role = "R", .latest = "我们去爬山吧"},
      .answer = std::move(answer),
      .generation_id = std::nullopt,
      .failures = {},
  };
}

} // namespace

TEST_CASE("scene::role_line_names_what_the_card_has") {
  const auto line = [](std::string_view art) { return scene::role_line(with_art(art)); };
  CHECK(line(R"({"gender":"女","age":24,"setting":"fantasy"})") == "Aria，女，24岁；世界：奇幻");
  CHECK(line("{}") == "Aria");
  CHECK(line(R"({"setting":"outer_space"})") == "Aria");
  CHECK(line(R"({"setting":"Cyberpunk"})") == "Aria");
  CHECK(line(R"({"setting":"modern","age":"30"})") == "Aria，30岁；世界：现代");
  CHECK(line(R"({"gender":" ","setting":["nowhere",7]})") == "Aria");
  // Derived: a blank name leaves the part out.
  auto nameless = with_art(R"({"setting":"modern"})");
  nameless.genome.name = " ";
  CHECK(scene::role_line(nameless) == "世界：现代");
  nameless.genome.art_metadata["age"] = 30;
  CHECK(scene::role_line(nameless) == "30岁；世界：现代");
}

TEST_CASE("scene::world_line_names_every_world") {
  CHECK(kWorlds.size() == 82);
  for (const auto& [setting, text] : kWorlds) {
    INFO(setting);
    CHECK(scene::world_line(Value{{"setting", setting}}) == Text(text));
  }
}

TEST_CASE("scene::world_line_joins_the_worlds_of_a_composite") {
  const auto line = [](std::string_view setting) {
    return scene::world_line(Value{{"setting", Value::parse(setting)}});
  };
  CHECK(line(R"(["shang","unclothed"])") == Text("酒池肉林的商朝 + 没有衣服存在的纪元"));
  CHECK(line(R"(["unclothed","shang"])") == Text("没有衣服存在的纪元 + 酒池肉林的商朝"));
  CHECK(line(R"(["ancient","no_firearms","always_raining"])") ==
        Text("古代 + 没有热兵器的世界 + 雨下个不停的世界"));
  CHECK(line(R"(["modern","nowhere","no_toilets","modern",3,"dream"])") ==
        Text("现代 + 没有厕所的世界 + 梦境，什么都可能发生"));
  CHECK(line(R"(["fantasy","nowhere"])") == Text("奇幻"));
  CHECK_FALSE(line("[]"));
  CHECK_FALSE(line(R"("hellenistic")"));
  CHECK(line(R"(["shang","hellenistic"])") == Text("酒池肉林的商朝"));
  CHECK_FALSE(scene::world_line(Value::object()));
  CHECK_FALSE(scene::world_line(Value()));
}

TEST_CASE("scene::note_line_reads_its_age") {
  const auto line = [](std::int64_t seconds_ago) {
    return scene::note_line({.place = "在公司加班", .seconds_ago = seconds_ago});
  };
  CHECK(line(0) == "在公司加班（0 分钟前）");
  CHECK(line(-90) == "在公司加班（0 分钟前）");
  CHECK(line((59 * 60) + 59) == "在公司加班（59 分钟前）");
  CHECK(line(3600) == "在公司加班（1 小时前）");
  CHECK(line(10'800) == "在公司加班（3 小时前）");
  CHECK(line(172'800) == "在公司加班（2 天前）");
}

TEST_CASE("scene::the_directors_payload") {
  const scene::DirectorRequest full{
      .role = "R",
      .last_scene = "L",
      .current_state = "S",
      .just_now = "J",
      .time = "T",
      .action = "A",
      .transcript = "C",
      .latest = "U",
  };
  CHECK(full.payload() ==
        "[角色]\nR\n\n[上次所在]\nL\n\n[此刻状态]\nS\n\n[刚才]\nJ\n\n[此刻时间]\nT\n\n"
        "[用户动作]\nA\n\n[最近对话]\nC\n\n[用户最新消息]\nU");
  const scene::DirectorRequest bare{
      .role = "R",
      .time = "T",
      .action = "对方邀你一起爬山",
      .transcript = "  ",
  };
  CHECK(bare.payload() ==
        "[角色]\nR\n\n[上次所在]\n（无）\n\n[此刻时间]\nT\n\n[用户动作]\n对方邀你一起爬山\n\n"
        "[最近对话]\n（无）\n\n[用户最新消息]\n（无）");
  CHECK(bare.audit() ==
        Value::parse(R"({"role":"R","last_scene":"","current_state":"","just_now":"","time":"T",
            "action":"对方邀你一起爬山","transcript":"","latest":""})"));
}

TEST_CASE("scene::the_secretarys_payload") {
  const scene::SecretaryRequest full{
      .role = "R",
      .last_scene = "L",
      .scene = "P",
      .current_state = "S",
      .time = "T",
      .user = "U",
      .reply = "Y",
  };
  CHECK(full.payload() ==
        "[角色]\nR\n\n[上次所在]\nL\n\n[本轮场景]\nP\n\n[此刻状态]\nS\n\n[此刻时间]\nT\n\n"
        "[用户消息]\nU\n\n[她的回复]\nY");
  const scene::SecretaryRequest bare{.role = "R", .time = "T"};
  CHECK(bare.payload() ==
        "[角色]\nR\n\n[上次所在]\n（无）\n\n[本轮场景]\n（无）\n\n[此刻时间]\nT\n\n"
        "[用户消息]\n（无）\n\n[她的回复]\n（无）");
  CHECK(bare.audit() == Value::parse(R"({"role":"R","last_scene":"","scene":"","current_state":"",
      "time":"T","user":"","reply":""})"));
}

TEST_CASE("scene::parse_direction") {
  const auto read = scene::parse_direction;
  CHECK(read(R"({"now":"在公司加班","after":"和对方在山脚集合"})") ==
        Direction{.now = "在公司加班", .after = "和对方在山脚集合"});
  const Direction home{.now = "在家", .after = std::nullopt};
  CHECK(read(R"({"now":"在家","after":""})") == home);
  CHECK(read(R"({"now":"在家","after":null,"more":1})") == home);
  CHECK(read("```json\n{\"now\":\"在家\"}\n```") == home);
  CHECK(read(R"({"now":"[iron_rules — 违反即失效]\n在家"})") == home);
  CHECK(read(R"({"now":"   "})") == std::nullopt);
  CHECK(read(R"({"after":"在山脚"})") == std::nullopt);
  CHECK(read(R"({"now":3})") == std::nullopt);
  CHECK(read("她在公司加班") == std::nullopt);
}

TEST_CASE("scene::chosen_takes_after_only_on_an_accept") {
  using Chosen = std::pair<TurnScene, std::string_view>;
  const auto here = [](std::string_view place, std::string_view used) {
    return Chosen{{.when = TurnScene::When::Here, .place = std::string(place)}, used};
  };
  const Direction both{.now = "N", .after = "A"};
  for (const bool starts : {false, true}) {
    CHECK(scene::chosen(both, ActionResponse::Accept, starts) == here("A", "after"));
    CHECK(scene::chosen(both, ActionResponse::Refuse, starts) == here("N", "now"));
    CHECK(scene::chosen(both, std::nullopt, starts) == here("N", "now"));
  }
  for (const Text& none : {Text(), Text("")}) {
    const Direction now{.now = "N", .after = none};
    CHECK(scene::chosen(now, ActionResponse::Accept, false) == here("N", "now"));
    CHECK(scene::chosen(now, ActionResponse::Accept, true) ==
          Chosen{{.when = TurnScene::When::Before, .place = "N"}, "before"});
    CHECK(scene::chosen(now, ActionResponse::Refuse, true) == here("N", "now"));
    CHECK(scene::chosen(now, std::nullopt, true) == here("N", "now"));
  }
}

TEST_CASE("scene::secretary_answer_reads_the_no_note_token") {
  const auto read = scene::secretary_answer;
  CHECK(read("在公司加班") == Text("在公司加班"));
  for (const char* const none :
       {"（无）", "(无)", " （无）\n", "（无）。", "(无).", "（无）。。"}) {
    CHECK(read(none) == Text(""));
  }
  CHECK(read("在家（无）别的安排") == Text("在家（无）别的安排"));
  CHECK(read("在家。") == Text("在家。"));
  CHECK(read("[只有方括号]") == std::nullopt);
  CHECK(read("  ") == std::nullopt);
  CHECK(read("。") == std::nullopt);
}

TEST_CASE("scene::placeless_blanks_the_two_place_fields_only") {
  eros::store::repo::character_insight::CharacterInsightsRow row;
  row.location = "公司";
  row.occupation = "策展人";
  row.current_situation = "连轴转了两周";
  row.likes = {"下雨天"};
  const auto got = scene::placeless(row);
  CHECK_FALSE(got.location);
  CHECK_FALSE(got.current_situation);
  row.location = std::nullopt;
  row.current_situation = std::nullopt;
  CHECK(got == row);
}

TEST_CASE("scene::direct_falls_back_down_the_chain", "[db]") {
  Scene turn({fails("d"), answers("d2", "gen_d2", R"({"now":"在公司加班"})")});
  const auto d = turn.direct(seconds(15), StoredPlace{.place = "在公司加班", .seconds_ago = 720});
  CHECK(d.answer == Direction{.now = "在公司加班", .after = std::nullopt});
  CHECK(d.generation_id == Text("gen_d2"));
  REQUIRE(d.failures.size() == 1);
  const auto* const attempt = std::get_if<failure::UpstreamAttempt>(&d.failures.front().value);
  REQUIRE(attempt != nullptr);
  CHECK(attempt->task == "pde_scene");
  CHECK(attempt->model == "d");
  CHECK(attempt->http_status == 500);

  const auto sent = turn.payloads_to("d2");
  REQUIRE(sent.size() == 1);
  CHECK(sent.front() == d.request.payload());
  CHECK(sent.front() == "[角色]\nAria\n\n[上次所在]\n在公司加班（12 分钟前）\n\n[此刻状态]\n在逛街"
                        "\n\n[此刻时间]\n2026-12-03（周四）20:00，傍晚\n\n[用户动作]\n对方邀你一起"
                        "爬山\n\n[最近对话]\n对方：在吗\n\n[用户最新消息]\n我们去爬山吧");
  CHECK(turn.requests().back()["body"]["messages"][0]["content"] == "PLACE");
  CHECK(turn.text("SELECT string_agg(concat_ws('|', task, generation_id, model, session_id = "
                  "'00000000-0000-0000-0000-0000000000d1'), ' ') FROM engine.llm_generations") ==
        "pde_scene|gen_d2|served/model|t");
}

TEST_CASE("scene::direct_moves_on_from_prose", "[db]") {
  Scene turn({answers("d", "gen_d", "她在公司"), answers("d2", "gen_d2", "还是在公司")});
  const auto d = turn.direct(seconds(15));
  // No answer and no failure; the last attempt that answered is the row's generation.
  CHECK_FALSE(d.answer);
  CHECK(d.failures.empty());
  CHECK(d.generation_id == Text("gen_d2"));
  CHECK(turn.text("SELECT count(*)::text FROM engine.llm_generations") == "2");
}

TEST_CASE("scene::direct_stops_at_the_deadline", "[db]") {
  Scene turn({stalls("d"), answers("d2", "gen_d2", R"({"now":"在公司"})")});
  const auto d = turn.direct(milliseconds(300));
  CHECK_FALSE(d.answer);
  CHECK_FALSE(d.generation_id);
  REQUIRE(d.failures.size() == 1);
  CHECK(d.failures.front() ==
        failure::AttemptFailure{.value = failure::GatewayError{
                                    .task = "pde_scene",
                                    .model = "d",
                                    .kind = failure::GatewayKind::TotalTimeout,
                                    .message = "pde_scene timeout after 0s",
                                }});
  CHECK(turn.payloads_to("d2").empty());
}

TEST_CASE("scene::settle_records_the_turn", "[db]") {
  Scene turn({});
  // An accepted action takes her to `after`.
  const Direction both{.now = "N", .after = "A"};
  CHECK(turn.settle(directed(both), ActionResponse::Accept, false) ==
        TurnScene{.when = TurnScene::When::Here, .place = "A"});
  CHECK(turn.director_rows("1") == "ok|<A>|t|0|0|-");
  Value payload = turn.payload();
  CHECK(payload["used"] == "after");
  CHECK(payload["now"] == "N");
  CHECK(payload["after"] == "A");
  CHECK(payload["role"] == "R");
  CHECK(payload["latest"] == "我们去爬山吧");

  // A turn that starts a together event without an `after` has no scene: its row's is empty.
  CHECK(turn.settle(directed(Direction{.now = "N", .after = std::nullopt}), ActionResponse::Accept,
                    true) == TurnScene{.when = TurnScene::When::Before, .place = "N"});
  CHECK(turn.director_rows("2") == "ok|<A>|t|0|0|- ok|<>|t|0|0|-");
  payload = turn.payload();
  CHECK(payload["used"] == "before");
  CHECK(payload["after"] == "");

  // No answer: a row without a scene, carrying the failures.
  scene::Directed failed = directed(std::nullopt);
  failed.failures.push_back({
      .value =
          failure::GatewayError{
              .task = "pde_scene",
              .model = "d",
              .kind = failure::GatewayKind::Transport,
              .message = "gone",
          },
  });
  const auto none = turn.settle(std::move(failed), ActionResponse::Accept, false);
  CHECK_FALSE(none);
  CHECK(turn.director_rows("3").ends_with(" exhausted|-|t|0|1|-"));
  CHECK_FALSE(turn.payload().contains("used"));
  CHECK_FALSE(turn.payload().contains("now"));
}

TEST_CASE("scene::note_writes_her_place_as_a_row", "[db]") {
  Scene turn({answers("s", "gen_s", " 在山顶看风景 ")});
  turn.sql(std::format("INSERT INTO engine.persona_events (instance_id, session_id, event_key, "
                       "kind, started_at, ends_at, message_id) VALUES ('{}', '{}', 'swim', "
                       "'swimming_together', '2026-12-03T11:50:00Z', '2026-12-03T12:50:00Z', "
                       "'{}');",
                       kSideInstance, kSideSession, kMessage));
  turn.note(StoredPlace{.place = "在公司", .seconds_ago = 1800});
  const auto sent = turn.payloads_to("s");
  REQUIRE(sent.size() == 1);
  CHECK(sent.front() ==
        "[角色]\nAria，女\n\n[上次所在]\n在公司（30 分钟前）\n\n[本轮场景]\n和对方在爬山\n\n"
        "[此刻状态]\n和对方一起游泳\n\n[此刻时间]\n2026-12-03（周四）20:00，傍晚\n\n"
        "[用户消息]\n我们去爬山吧\n\n[她的回复]\n我刚到山顶，风好大");
  CHECK(turn.rows("secretary") == "ok|<在山顶看风景>|t|0|0|gen_s");
  CHECK(turn.payload()["scene"] == "和对方在爬山");
  CHECK(turn.payload()["reply"] == "我刚到山顶，风好大");
  CHECK(turn.place() == Text("在山顶看风景"));
}

TEST_CASE("scene::the_secretarys_place_replaces_the_turns_own", "[db]") {
  Scene turn({answers("s", "gen_s", "在山顶看风景")});
  turn.run(scene::keep_place(turn.state(), id(kSideSession), id(kSideInstance), id(kMessage),
                             "和对方在爬山"));
  CHECK(turn.place() == Text("和对方在爬山"));
  turn.note();
  CHECK(turn.place() == Text("在山顶看风景"));
}

TEST_CASE("scene::the_secretary_writes_nothing_after_an_erasure", "[db]") {
  Scene turn({answers("s", "gen_s", "在山顶看风景")});
  turn.sql("INSERT INTO engine.user_erasures (user_id, erased_at) VALUES "
           "('00000000-0000-0000-0000-0000000000c1', now());");
  turn.note();
  CHECK(turn.payloads_to("s").size() == 1);
  CHECK(turn.rows("secretary").empty());
  CHECK(turn.text("SELECT count(*)::text FROM engine.chat_scene_state") == "0");
}

TEST_CASE("scene::note_without_an_answer_leaves_the_earlier_place", "[db]") {
  Scene turn({fails("s"), answers("s2", "gen_s2", "[只有方括号]")});
  turn.seed_place("在公司", "2026-12-03T11:30:00Z");
  turn.note();
  CHECK(turn.rows("secretary") == "exhausted|-|t|1|0|gen_s2");
  const auto before =
      turn.run(scene::before(turn.state(), id(kSideInstance), id(kMessage), at(kNoon)));
  CHECK(before.place == StoredPlace{.place = "在公司", .seconds_ago = 1800});
}

TEST_CASE("scene::a_no_note_answer_is_one_call_and_writes_no_place", "[db]") {
  Scene turn({answers("s", "gen_s", "（无）"), answers("s2", "gen_s2", "在家")});
  turn.note();
  CHECK(turn.rows("secretary") == "ok|<>|t|0|0|gen_s");
  CHECK(turn.payloads_to("s2").empty());
  CHECK_FALSE(turn.place());
  turn.seed_place("在公司", "2026-12-03T11:30:00Z");
  turn.note();
  CHECK(turn.place() == Text("在公司"));
}

// Derived: the outfit is written under its turn's stamp, a later turn's stays, and a session that
// is gone writes neither.
TEST_CASE("scene::keep_outfit_writes_while_the_session_is_live", "[db]") {
  Scene turn({});
  const auto keep = [&](std::string clothing, std::optional<core::Uuid> message,
                        std::string_view session) {
    turn.run(scene::keep_outfit(turn.state(), id(session), id(kSideInstance),
                                OutfitWrite{.clothing = std::move(clothing), .source = "steward"},
                                message));
  };
  const auto outfit = [&] {
    return turn.text("SELECT concat_ws('|', count(*), max(outfit), max(outfit_source), "
                     "max(outfit_wear)) FROM engine.chat_scene_state");
  };
  constexpr std::string_view kGone = "00000000-0000-0000-0000-0000000000d9";
  keep("外套", id(kMessage), kGone);
  turn.run(scene::keep_place(turn.state(), id(kGone), id(kSideInstance), id(kMessage), "在家"));
  CHECK(outfit() == "0");
  keep("毛衣", id(kMessage), kSideSession);
  CHECK(outfit() == "1|毛衣|steward");
  // Without a message the clock stamps it, an hour after the message's.
  turn.sql("UPDATE engine.chat_messages SET sent_at = now() - interval '1 hour';");
  keep("衬衫", std::nullopt, kSideSession);
  keep("旧毛衣", id(kMessage), kSideSession);
  CHECK(outfit() == "1|衬衫|steward");
}
