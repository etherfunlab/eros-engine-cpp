// SPDX-License-Identifier: MIT
#include "pipeline/scene.hpp"

#include "app_state.hpp"
#include "cancelled.hpp"
#include "dto.hpp"
#include "log.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/inner_state.hpp"
#include "pipeline/picture_state.hpp"
#include "pipeline/signals.hpp"
#include "prompt/prompt.hpp"
#include "task.hpp"
#include "timeout.hpp"

#include "eros/core/debug_str.hpp"
#include "eros/core/events.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/character_insight.hpp"
#include "eros/store/repo/events.hpp"
#include "eros/store/repo/scene.hpp"
#include "eros/store/repo/scene_state.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline::scene {

namespace {

namespace asio = boost::asio;
namespace scene_events = store::repo::scene;
namespace scene_state = store::repo::scene_state;
using core::CompanionPersona;
using core::Setting;
using llm::failure::AttemptFailure;
using llm::model_config::ResolvedScene;
using llm::model_config::SCENE_DIRECTOR_TASK;
using llm::model_config::SCENE_SECRETARY_TASK;
using log::kTarget;
using Clock = std::chrono::steady_clock;

// The body a payload writes for a section that has nothing.
constexpr std::string_view NONE = "（无）";

// What the scene line calls a world.
std::string_view world_text(Setting setting) {
  switch (setting) {
  case Setting::Modern:
    return "现代";
  case Setting::Fantasy:
    return "奇幻";
  case Setting::Cyberpunk:
    return "赛博朋克";
  case Setting::Wasteland:
    return "末日废土";
  case Setting::Steampunk:
    return "蒸汽朋克";
  case Setting::Digital:
    return "电子未来，人人都是活在数据里的数字生命";
  case Setting::MonsterTrainer:
    return "精灵训练师";
  case Setting::Ancient:
    return "古代";
  case Setting::Medieval:
    return "中世纪";
  case Setting::Renaissance:
    return "文艺复兴";
  case Setting::AgeOfDiscovery:
    return "大航海时代";
  case Setting::IndustrialRevolution:
    return "工业革命";
  case Setting::Mmorpg:
    return "网游里的冒险世界";
  case Setting::Steppe:
    return "草原上的游牧人家，逐水草而居";
  case Setting::AncientRome:
    return "古罗马";
  case Setting::AncientGreece:
    return "古希腊";
  case Setting::AncientEgypt:
    return "古埃及";
  case Setting::Paleolithic:
    return "旧石器时代";
  case Setting::Shang:
    return "酒池肉林的商朝";
  case Setting::Space:
    return "外星人与武士同在的宇宙时代";
  case Setting::CommunistUtopia:
    return "共产主义大同世界";
  case Setting::Dream:
    return "梦境，什么都可能发生";
  case Setting::WartimeSpy:
    return "二战到冷战年代的特工世界";
  case Setting::Unclothed:
    return "没有衣服存在的纪元";
  case Setting::BattleMaidens:
    return "美斗士的大陆，斗士们不怕裸体";
  case Setting::WizardSchool:
    return "巫师与魔法学校的世界，魔法藏在寻常人看不见的地方";
  case Setting::Technocracy:
    return "理工至上，人人崇尚科学与数学，工程师与科学家说了算";
  case Setting::Upheaval:
    return "礼崩乐坏、新旧时代交替的动荡年代";
  case Setting::Rebuilding:
    return "战争刚结束、百废待兴的新时代";
  case Setting::AlienArrival:
    return "外星文明的舰队正在驶来，人类活在倒计时里";
  case Setting::DawnOfCreation:
    return "天地初开、万物刚被创造的时代";
  case Setting::DrownedWorld:
    return "陆地全部沉没，人类在海上漂流求生";
  case Setting::UncannyPowers:
    return "有人身怀奇异能力，在暗中对决的世界";
  case Setting::Artists:
    return "人人都是艺术家的世界";
  case Setting::Philosophers:
    return "人人都是哲学家的世界";
  case Setting::Economists:
    return "人人都是经济学家的世界";
  case Setting::DarkAge:
    return "文明衰落、蒙昧笼罩的黑暗时代";
  case Setting::EternalNight:
    return "太阳不再升起的永夜";
  case Setting::EternalDay:
    return "太阳永不落下的永昼";
  case Setting::Frozen:
    return "冰封的世界，人类在冰雪里求生";
  case Setting::Rainforest:
    return "雨林深处的部落生活";
  case Setting::Harmony:
    return "大同世界，天下为公，讲信修睦";
  case Setting::Outbreak:
    return "病毒爆发、丧尸横行的世界，人人都极爱干净";
  case Setting::SurvivalCrisis:
    return "人类濒临灭绝，繁衍被看得高于一切";
  case Setting::BodyCult:
    return "崇尚烟酒、草药与健身的城邦，人人自恋，乐于展示裸体，讲究妆容与体面，衣袍之下却是敞开的";
  case Setting::LastTrain:
    return "末日后的废土上，全人类都活在一列不停的列车里";
  case Setting::BoomYears:
    return "经济腾飞的年代，人人爱钱，霓虹与 city pop 的都市";
  case Setting::ArabianNights:
    return "《一千零一夜》里的哈里发黄金时代";
  case Setting::GreatDepression:
    return "大萧条的年代，百业凋敝";
  case Setting::CrimeCity:
    return "犯罪率高的城市，人人爱冒险，也爱偷东西";
  case Setting::BeastfolkTown:
    return "人与兽人混居的市井小城，日子邋遢散漫";
  case Setting::NinjaVillage:
    return "忍者的隐里";
  case Setting::FairyTale:
    return "童话世界，公主、城堡与会说话的动物";
  case Setting::Vikings:
    return "维京海盗的时代";
  case Setting::Vedic:
    return "吠陀时代";
  case Setting::Mesopotamia:
    return "两河流域的美索不达米亚";
  case Setting::DinosaurAge:
    return "恐龙横行的时代";
  case Setting::Atlantis:
    return "亚特兰蒂斯，人人耽于享受：泡汤、按摩、桑拿、美酒、烟草与药草，没有武器，爱穿漂亮衣服，"
           "爱照镜子";
  case Setting::SlaveFeudal:
    return "奴隶制的封建社会，主人与奴隶界限分明";
  case Setting::SilkRoad:
    return "西域丝绸之路上的驼队与绿洲城邦";
  case Setting::Mesoamerica:
    return "玛雅、阿兹特克的古文明城邦";
  case Setting::LandOfTheDead:
    return "亡灵的国度，逝者在节日里与家人团聚";
  case Setting::Atompunk:
    return "原子朋克";
  case Setting::DeepSpace:
    return "人类在太空航行与定居的时代：深空飞船、星际舰队与月球基地";
  case Setting::MechaWar:
    return "人类驾驶巨型人形兵器迎击来敌的时代，从地球的要塞都市打到太空殖民地";
  case Setting::Nature:
    return "大自然里的乡野人家，靠耕种、放牧、渔猎与山林为生";
  case Setting::Seaside:
    return "海边与海岛的渔村，靠打渔与大海为生";
  case Setting::RemoteIsland:
    return "与世隔绝的小岛";
  case Setting::WildWest:
    return "西部牛仔的年代";
  case Setting::PoliceState:
    return "警察国家，处处有人盯着";
  case Setting::PenguinRule:
    return "企鹅统治人类的世界";
  case Setting::TimeCurrency:
    return "时间就是货币的世界，寿命可以买卖";
  case Setting::Drinkers:
    return "人人爱喝酒、味觉灵敏的世界";
  case Setting::ErosFirst:
    return "性爱至上的世界，人人把欢爱看作头等大事";
  case Setting::NoUnderwear:
    return "没有人穿内衣的世界";
  case Setting::NoOuterwear:
    return "没有人穿外衣的世界，只穿内衣、泳装、浴袍、浴巾和性感睡衣";
  case Setting::LeafClothes:
    return "只能用树叶当衣服的世界";
  case Setting::NoFirearms:
    return "没有热兵器的世界";
  case Setting::AlwaysRaining:
    return "雨下个不停的世界";
  case Setting::NoToilets:
    return "没有厕所的世界";
  case Setting::Undersea:
    return "海底的水世界，人们生活在水下";
  case Setting::VideoGame:
    return "电子游戏里的世界";
  }
  return "";
}

// Whether a payload section with a blank body is written as `（无）` or dropped.
enum class When : std::uint8_t { Always, Present };

struct Section {
  std::string_view label;
  std::string_view body;
  When when;
};

// The body as the payload sends it: the text as given, empty when it is blank.
std::string_view kept(std::string_view body) { return core::trim(body).empty() ? "" : body; }

std::string render(std::initializer_list<Section> sections) {
  std::string out;
  for (const Section& section : sections) {
    std::string_view body = kept(section.body);
    if (body.empty()) {
      if (section.when == When::Present) {
        continue;
      }
      body = NONE;
    }
    if (!out.empty()) {
      out += "\n\n";
    }
    out += std::format("[{}]\n{}", section.label, body);
  }
  return out;
}

struct RawDirection {
  std::optional<std::string> now;
  std::optional<std::string> after;
};

RawDirection read_direction(core::json::JsonReader& reader) {
  constexpr auto FIELDS = std::to_array<std::string_view>({"now", "after"});
  constexpr std::array<bool, FIELDS.size()> DEFAULTS{false, false};
  RawDirection out;
  dto::read_struct(reader, "struct Direction", FIELDS, DEFAULTS, false, [&](std::size_t i) {
    (i == 0 ? out.now : out.after) = dto::read_optional_string(reader);
  });
  return out;
}

// How long a chain may take: one deadline from its start for all of it, whose expiry ends it, or a
// limit for each attempt, whose expiry moves on to the next model.
struct Budget {
  Clock::duration limit;
  bool whole;
};

// What a chain concluded: the answer, none when no model gave one, the generation of the attempt
// that answered last, and the failed attempts.
template <class T> struct Chain {
  std::optional<T> answer;
  std::optional<std::string> generation_id;
  std::vector<AttemptFailure> failures;
};

llm::openrouter::ChatRequest request_for(const ResolvedScene& config, std::string_view task,
                                         const std::string& model, const std::string& payload) {
  llm::openrouter::ChatRequest request;
  request.model = model;
  request.messages.push_back({.role = "system", .content = config.prompt});
  request.messages.push_back({.role = "user", .content = payload});
  request.temperature = static_cast<float>(config.temperature);
  request.max_tokens = config.max_tokens;
  request.sampling = config.sampling;
  request.task = task;
  return request;
}

AttemptFailure timeout_failure(const std::string& task, const std::string& model,
                               Clock::duration limit) {
  return {
      .value =
          llm::failure::GatewayError{
              .task = task,
              .model = model,
              .kind = llm::failure::GatewayKind::TotalTimeout,
              .message =
                  std::format("{} timeout after {}s", task,
                              std::chrono::duration_cast<std::chrono::seconds>(limit).count()),
          },
  };
}

// Asks `task` the `payload`, one attempt per model. A transport error, a timeout and an answer
// `parse` does not take move on. Each answered attempt is recorded in `llm_generations`.
template <class T>
asio::awaitable<Chain<T>> run_chain(AppState state, ResolvedScene config, std::string task,
                                    core::Uuid session_id, std::string payload, Budget budget,
                                    std::optional<T> (*parse)(std::string_view)) {
  const std::string task_field = core::json::debug_str(task);
  const Clock::time_point started = Clock::now();
  std::vector<std::string> models{config.model};
  models.insert(models.end(), config.fallback_model.begin(), config.fallback_model.end());
  Chain<T> out;
  for (const std::string& model : models) {
    const Clock::duration left =
        budget.whole ? std::max(started + budget.limit - Clock::now(), Clock::duration::zero())
                     : budget.limit;
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto response = co_await timeout(
        left, state.openrouter->execute(request_for(config, task, model, payload)));
    if (!response) {
      log::warn(kTarget, std::format("scene: timeout task={} model={}", task_field, model));
      out.failures.push_back(timeout_failure(task, model, budget.limit));
      if (budget.whole) {
        break;
      }
      continue;
    }
    if (!*response) {
      log::warn(kTarget, std::format("scene: model error; next task={} model={} error={}",
                                     task_field, model, to_string(response->error())));
      out.failures.push_back(AttemptFailure::from_llm_error(task, model, response->error()));
      continue;
    }
    const llm::openrouter::ChatResponse& answer = **response;
    GenerationRecord generation{
        .task = task,
        .session_id = session_id,
        .generation_id = answer.generation_id,
        .model = answer.model,
        .served_model = answer.model,
        .usage = answer.usage,
    };
    out.generation_id = co_await record_generation(state.pool, std::move(generation));
    out.answer = parse(answer.reply);
    if (out.answer) {
      break;
    }
    log::warn(kTarget,
              std::format("scene: no usable answer; next task={} model={}", task_field, model));
  }
  co_return out;
}

// A row's `status`.
std::string_view status_of(bool answered) { return answered ? "ok" : "exhausted"; }

// Where a row that is written only while a session is live stands: that session, and the place
// written with it.
struct LiveSession {
  core::Uuid id;
  std::optional<std::string> place;
};

asio::awaitable<std::expected<std::optional<core::Uuid>, store::Error>>
record_row(store::Pool pool, std::optional<LiveSession> live, scene_events::SceneEventInsert row) {
  if (live) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_return co_await scene_events::record_if_live(pool, live->id, std::move(row),
                                                    std::move(live->place));
  }
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
  co_return co_await scene_events::record(pool, std::move(row));
}

// Writes a row within `AUDIT_WRITE_TIMEOUT`; one that fails or stalls is warned and dropped.
asio::awaitable<void> write_row(store::Pool pool, std::optional<LiveSession> live,
                                scene_events::SceneEventInsert row) {
  const std::string role = core::json::debug_str(row.role);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto written =
      co_await timeout(AUDIT_WRITE_TIMEOUT, record_row(pool, std::move(live), std::move(row)));
  if (!written) {
    log::warn(kTarget, std::format("scene: row write timed out role={}", role));
  } else if (!*written) {
    log::warn(kTarget, std::format("scene: row write failed role={} error={}", role,
                                   store::to_string(written->error())));
  } else if (!**written) {
    log::debug(kTarget, std::format("scene: row dropped, its session is not live role={}", role));
  }
}

// How a write of `what`, `place` or `outfit`, to the scene state ended.
void log_kept(std::string_view what, core::Uuid instance_id,
              const std::optional<std::expected<bool, store::Error>>& written) {
  const std::string instance = instance_id.to_string();
  if (!written) {
    log::warn(kTarget, std::format("scene: {} write timed out instance={}", what, instance));
  } else if (!*written) {
    log::warn(kTarget, std::format("scene: {} write failed instance={} error={}", what, instance,
                                   store::to_string(written->error())));
  } else if (!**written) {
    log::debug(kTarget, std::format("scene: {} not written instance={}", what, instance));
  }
}

// The events under way at `now` as the composer's `[此刻状态]` words them. A failed read is warned
// and reads as none.
asio::awaitable<std::optional<std::string>> events_state(store::Pool pool, core::Uuid instance_id,
                                                         std::optional<core::Health> period,
                                                         core::Timestamp now,
                                                         bool romance_compatible) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto current =
      co_await store::repo::events::current(pool, instance_id, std::nullopt, now, period);
  if (!current) {
    log::warn(kTarget, std::format("scene: event read failed instance={} error={}",
                                   instance_id.to_string(), store::to_string(current.error())));
    co_return std::nullopt;
  }
  co_return picture_state_of(*current, std::nullopt, romance_compatible);
}

} // namespace

std::string role_line(const CompanionPersona& persona) {
  std::string out{core::trim(persona.genome.name)};
  const auto add = [&out](std::string_view separator, std::string_view part) {
    if (!out.empty()) {
      out += separator;
    }
    out += part;
  };
  if (const auto gender = prompt::meta_str(persona, "gender")) {
    if (const std::string_view word = core::trim(*gender); !word.empty()) {
      add("，", word);
    }
  }
  if (const auto age = prompt::meta_i32(persona, "age")) {
    add("，", std::format("{}岁", *age));
  }
  if (const auto world = world_line(persona.genome.art_metadata)) {
    add("；", std::format("世界：{}", *world));
  }
  return out;
}

std::optional<std::string> world_line(const core::Value& art_metadata) {
  const auto setting = art_metadata.find("setting");
  const auto worlds = core::Worlds::from_card(setting == art_metadata.end() ? nullptr : &*setting);
  if (!worlds) {
    return std::nullopt;
  }
  std::string out;
  for (const Setting member : worlds->members()) {
    out += out.empty() ? "" : " + ";
    out += world_text(member);
  }
  return out;
}

std::string note_line(const scene_state::StoredPlace& place) {
  const std::string age =
      place.seconds_ago < 3600
          ? std::format("{} 分钟", std::max<std::int64_t>(place.seconds_ago, 0) / 60)
          : prompt::span_text(core::Duration::seconds(place.seconds_ago));
  return std::format("{}（{}前）", place.place, age);
}

std::string DirectorRequest::payload() const {
  return render({
      {.label = "角色", .body = role, .when = When::Always},
      {.label = "上次所在", .body = last_scene, .when = When::Always},
      {.label = "此刻状态", .body = current_state, .when = When::Present},
      {.label = "刚才", .body = just_now, .when = When::Present},
      {.label = "此刻时间", .body = time, .when = When::Always},
      {.label = "用户动作", .body = action, .when = When::Present},
      {.label = "最近对话", .body = transcript, .when = When::Always},
      {.label = "用户最新消息", .body = latest, .when = When::Always},
  });
}

core::Value DirectorRequest::audit() const {
  core::Value out = core::Value::object();
  out["role"] = kept(role);
  out["last_scene"] = kept(last_scene);
  out["current_state"] = kept(current_state);
  out["just_now"] = kept(just_now);
  out["time"] = kept(time);
  out["action"] = kept(action);
  out["transcript"] = kept(transcript);
  out["latest"] = kept(latest);
  return out;
}

std::string SecretaryRequest::payload() const {
  return render({
      {.label = "角色", .body = role, .when = When::Always},
      {.label = "上次所在", .body = last_scene, .when = When::Always},
      {.label = "本轮场景", .body = scene, .when = When::Always},
      {.label = "此刻状态", .body = current_state, .when = When::Present},
      {.label = "此刻时间", .body = time, .when = When::Always},
      {.label = "用户消息", .body = user, .when = When::Always},
      {.label = "她的回复", .body = reply, .when = When::Always},
  });
}

core::Value SecretaryRequest::audit() const {
  core::Value out = core::Value::object();
  out["role"] = kept(role);
  out["last_scene"] = kept(last_scene);
  out["scene"] = kept(scene);
  out["current_state"] = kept(current_state);
  out["time"] = kept(time);
  out["user"] = kept(user);
  out["reply"] = kept(reply);
  return out;
}

std::optional<Direction> parse_direction(std::string_view raw) {
  const auto read = parse_llm_json(raw, read_direction);
  if (!read || !read->now) {
    return std::nullopt;
  }
  Direction out{.now = sanitize_inner_state(*read->now), .after = std::nullopt};
  if (out.now.empty()) {
    return std::nullopt;
  }
  if (read->after) {
    if (std::string after = sanitize_inner_state(*read->after); !after.empty()) {
      out.after = std::move(after);
    }
  }
  return out;
}

std::pair<TurnScene, std::string_view>
chosen(const Direction& answer, std::optional<core::ActionResponse> response, bool starts) {
  if (response == core::ActionResponse::Accept) {
    if (answer.after && !answer.after->empty()) {
      return {{.when = TurnScene::When::Here, .place = *answer.after}, "after"};
    }
    if (starts) {
      return {{.when = TurnScene::When::Before, .place = answer.now}, "before"};
    }
  }
  return {{.when = TurnScene::When::Here, .place = answer.now}, "now"};
}

std::optional<std::string> secretary_answer(std::string_view raw) {
  std::string scene = sanitize_inner_state(raw);
  const std::string_view word = core::trim_end_matches(
      std::string_view(scene), [](char32_t c) { return c == U'。' || c == U'.'; });
  if (word.empty()) {
    return std::nullopt;
  }
  if (word == NONE || word == "(无)") {
    return std::string{};
  }
  return scene;
}

asio::awaitable<Directed> direct(AppState state, ResolvedScene config, CompanionPersona persona,
                                 core::Uuid session_id, DirectorAsk ask, Clock::duration budget) {
  const Clock::time_point started = Clock::now();
  Directed out;
  out.request = {
      .role = role_line(persona),
      .last_scene = ask.stored_place ? note_line(*ask.stored_place) : std::string{},
      .current_state = std::move(ask.current_state).value_or(""),
      .just_now = std::move(ask.just_now).value_or(""),
      .time = prompt::persona_local_time(persona, ask.now),
      .action = std::move(ask.action).value_or(""),
      .transcript = std::move(ask.transcript),
      .latest = std::move(ask.latest),
  };
  const Budget left{
      .limit = std::max(budget - (Clock::now() - started), Clock::duration::zero()),
      .whole = true,
  };
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto chain = co_await run_chain<Direction>(std::move(state), std::move(config),
                                             std::string(SCENE_DIRECTOR_TASK), session_id,
                                             out.request.payload(), left, parse_direction);
  out.answer = std::move(chain.answer);
  out.generation_id = std::move(chain.generation_id);
  out.failures = std::move(chain.failures);
  co_return out;
}

std::pair<std::optional<TurnScene>, std::vector<AttemptFailure>>
settle(const asio::any_io_executor& executor, const AppState& state, core::Uuid instance_id,
       core::Uuid session_id, core::Uuid message_id, Directed directed,
       std::optional<core::ActionResponse> response, bool starts) {
  core::Value payload = directed.request.audit();
  std::optional<TurnScene> scene;
  std::optional<std::string> row_scene;
  if (directed.answer) {
    auto [turn_scene, used] = chosen(*directed.answer, response, starts);
    payload["now"] = directed.answer->now;
    payload["after"] = directed.answer->after.value_or("");
    payload["used"] = used;
    row_scene = turn_scene.when == TurnScene::When::Here ? turn_scene.place : std::string{};
    scene = std::move(turn_scene);
  }
  const SplitFailures split = split_failures(directed.failures);
  spawn(executor, write_row(state.pool, std::nullopt,
                            {
                                .instance_id = instance_id,
                                .session_id = session_id,
                                .message_id = message_id,
                                .role = std::string(scene_events::ROLE_DIRECTOR),
                                .status = std::string(status_of(directed.answer.has_value())),
                                .scene = std::move(row_scene),
                                .payload = std::move(payload),
                                .generation_id = std::move(directed.generation_id),
                                .llm_attempts = column_of(split.llm_attempts),
                                .gateway_errors = column_of(split.gateway_errors),
                            }));
  return {std::move(scene), std::move(directed.failures)};
}

asio::awaitable<void> note(AppState state, ResolvedScene config, CompanionPersona persona,
                           core::Uuid session_id, core::Uuid driving_message,
                           std::optional<scene_state::StoredPlace> stored_place,
                           std::optional<std::string> turn_scene, std::string user,
                           std::string reply, prompt::NowContext now, bool romance_compatible) {
  const core::Uuid instance_id = persona.instance.id;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto current_state =
      co_await events_state(state.pool, instance_id, prompt::persona_traits(persona).cycle_health(),
                            now.now, romance_compatible);
  const SecretaryRequest request{
      .role = role_line(persona),
      .last_scene = stored_place ? note_line(*stored_place) : std::string{},
      .scene = std::move(turn_scene).value_or(""),
      .current_state = std::move(current_state).value_or(""),
      .time = prompt::persona_local_time(persona, now),
      .user = std::move(user),
      .reply = std::move(reply),
  };
  auto chain = co_await run_chain<std::string>(
      state, std::move(config), std::string(SCENE_SECRETARY_TASK), session_id, request.payload(),
      {.limit = SECRETARY_TIMEOUT, .whole = false}, secretary_answer);
  const SplitFailures split = split_failures(chain.failures);
  LiveSession live{.id = session_id, .place = std::nullopt};
  if (chain.answer && !chain.answer->empty()) {
    live.place = chain.answer;
  }
  scene_events::SceneEventInsert row{
      .instance_id = instance_id,
      .session_id = session_id,
      .message_id = driving_message,
      .role = std::string(scene_events::ROLE_SECRETARY),
      .status = std::string(status_of(chain.answer.has_value())),
      .scene = std::move(chain.answer),
      .payload = request.audit(),
      .generation_id = std::move(chain.generation_id),
      .llm_attempts = column_of(split.llm_attempts),
      .gateway_errors = column_of(split.gateway_errors),
  };
  co_await write_row(state.pool, std::move(live), std::move(row));
}

asio::awaitable<scene_state::SceneBefore> before(AppState state, core::Uuid instance_id,
                                                 std::optional<core::Uuid> driving_message,
                                                 core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto read = co_await scene_state::before(state.pool, instance_id, driving_message, now);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!read) {
    log::warn(kTarget, std::format("scene: state read failed instance={} error={}",
                                   instance_id.to_string(), store::to_string(read.error())));
    co_return scene_state::SceneBefore{};
  }
  co_return std::move(*read);
}

asio::awaitable<void> keep_place(AppState state, core::Uuid session_id, core::Uuid instance_id,
                                 core::Uuid driving_message, std::string scene) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto written = co_await timeout(
      AUDIT_WRITE_TIMEOUT, scene_state::set_place_if_live(state.pool, session_id, instance_id,
                                                          std::move(scene), driving_message));
  log_kept("place", instance_id, written);
}

asio::awaitable<void> keep_outfit(AppState state, core::Uuid session_id, core::Uuid instance_id,
                                  scene_state::OutfitWrite outfit,
                                  std::optional<core::Uuid> driving_message) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto written = co_await timeout(
      AUDIT_WRITE_TIMEOUT, scene_state::set_outfit_if_live(state.pool, session_id, instance_id,
                                                           std::move(outfit), driving_message));
  log_kept("outfit", instance_id, written);
}

store::repo::character_insight::CharacterInsightsRow
placeless(store::repo::character_insight::CharacterInsightsRow row) {
  row.location = std::nullopt;
  row.current_situation = std::nullopt;
  return row;
}

} // namespace eros::server::pipeline::scene
