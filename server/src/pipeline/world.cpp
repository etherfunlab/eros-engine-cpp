// SPDX-License-Identifier: MIT
#include "pipeline/world.hpp"

#include "app_state.hpp"
#include "dto.hpp"
#include "log.hpp"
#include "pipeline/interval.hpp"
#include "pipeline/scene.hpp"
#include "pipeline/signals.hpp"
#include "pipeline/story.hpp"
#include "pipeline/world_call.hpp"
#include "prompt/prompt.hpp"
#include "task.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/events.hpp"
#include "eros/store/repo/journal.hpp"
#include "eros/store/repo/story.hpp"
#include "eros/store/repo/world.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>
#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace eros::server::pipeline::world {

namespace asio = boost::asio;

namespace {

namespace repo = store::repo::world;
using core::json::JsonReader;
using llm::model_config::ResolvedWorldDirector;
using llm::model_config::ResolvedWorldStories;

constexpr std::string_view kTarget = "eros_engine_cpp::pipeline::world";

constexpr std::string_view WORLD_TASK = "world_director";
// Owners claimed per tick.
constexpr std::int64_t WORLD_PICK_BATCH = 5;
// A claim older than this is a crashed worker's.
constexpr std::chrono::seconds WORLD_CLAIM_STALE{1800};
constexpr std::int64_t WORLD_FEEDBACK_K = 15;
constexpr std::size_t WORLD_FRAGMENTS_PER_PERSONA_CAP = 6;
constexpr std::size_t WM_STORY_EVENTS_PER_PERSONA = 10;

// The rules every payload ends with. Rule 5, the world the round is set in, follows them in one of
// `worldview_sentence`'s wordings, then the rules that depend on the owner.
constexpr std::string_view WORLD_DIRECTOR_RULES =
    "规则：1) 用户是场外人：可以被角色们自然提及，但绝不能编造用户做过的事或说过的话。"
    "2) seed 描述角色之间的关系图与剧情弧线，供下一轮延续。"
    "3) 每个角色输出 digest（该角色视角的世界近况摘要，"
    "1-2 句）和 script_fragments（当期发生的具体事件片段，每条一句、自成一体、适合单独召回）。"
    "4) 只使用给出的 instance_id。";
constexpr std::string_view WORLD_DIRECTOR_WORLDVIEW_RULE =
    "5) 一切设定（时代、科技、地点、职业、事件）必须符合 worldview 描述的世界观，"
    "不得引入与其冲突的元素。";
constexpr std::string_view WORLD_DIRECTOR_WORLDVIEW_CLAUSE =
    "；角色自带的 world 是她出身的世界，与 worldview 冲突时以 worldview 为准。";
constexpr std::string_view WORLD_DIRECTOR_CARD_WORLD_RULE =
    "5) 每个角色的设定（时代、科技、地点、职业、事件）必须符合她自己的 world，"
    "没有 world 的角色生活在现代；world 不同的角色如何相遇由你安排，但不得改写任何角色的 world。";
// For a town.
constexpr std::string_view WORLD_TOWN_POST_RULES =
    "6) posts：为部分角色生成朋友圈式贴文（不是每个角色都要发；没有合适内容就输出空数组）。"
    "每条含 instance_id、content（贴文正文，第一人称）、publish_at（ISO-8601 时间戳，"
    "安排在未来一个周期内的自然时刻）。";
// For an owner whose stories are on. The numbers are labels: without a town there is no rule 6.
constexpr std::string_view WORLD_STORIES_WM_RULES =
    "7) 各角色的个人生活以其 recent_life 为准，剧本必须与之一致，不可矛盾；"
    "角色与用户的关系状态以 recent_life 为准，其他角色可以自然提及，但仍绝不编造用户的言行。";
// When a persona of the roster has a background under way.
constexpr std::string_view WORLD_BACKGROUND_RULES =
    "8) 带 current_background 的角色此刻处在该状态中，"
    "剧本必须与之一致（例：住院中的角色不会出现在聚会现场）。";

DirectorPersona read_director_persona(JsonReader& reader) {
  static constexpr std::array<std::string_view, 3> kFields{
      "instance_id",
      "digest",
      "script_fragments",
  };
  static constexpr std::array kDefaults{false, false, true};
  std::optional<core::Uuid> instance_id;
  std::optional<std::string> digest;
  std::vector<std::string> script_fragments;
  dto::read_struct(reader, "struct DirectorPersona", kFields, kDefaults, false, [&](std::size_t i) {
    if (i == 0) {
      instance_id = core::json::read_uuid(reader);
    } else if (i == 1) {
      digest = reader.read_string();
    } else {
      reader.begin_array("a sequence");
      while (reader.next_element()) {
        script_fragments.push_back(reader.read_string());
      }
    }
  });
  if (!instance_id) {
    reader.missing_field("instance_id");
  }
  if (!digest) {
    reader.missing_field("digest");
  }
  return {
      .instance_id = *instance_id,
      .digest = std::move(*digest),
      .script_fragments = std::move(script_fragments),
  };
}

DirectorOutput read_director_output(JsonReader& reader) {
  static constexpr std::array<std::string_view, 3> kFields{"seed", "personas", "posts"};
  static constexpr std::array kDefaults{false, false, true};
  std::optional<core::Value> seed;
  std::optional<std::vector<DirectorPersona>> personas;
  std::vector<core::Value> posts;
  dto::read_struct(reader, "struct DirectorOutput", kFields, kDefaults, false, [&](std::size_t i) {
    if (i == 0) {
      seed = reader.read_value();
    } else if (i == 1) {
      personas.emplace();
      reader.begin_array("a sequence");
      while (reader.next_element()) {
        personas->push_back(read_director_persona(reader));
      }
    } else {
      reader.begin_array("a sequence");
      while (reader.next_element()) {
        posts.push_back(reader.read_value());
      }
    }
  });
  if (!seed) {
    reader.missing_field("seed");
  }
  if (!personas) {
    reader.missing_field("personas");
  }
  return {
      .seed = std::move(*seed),
      .personas = std::move(*personas),
      .posts = std::move(posts),
  };
}

struct DirectorPost {
  core::Uuid instance_id;
  std::string content;
  std::string publish_at;
};

DirectorPost read_director_post(JsonReader& reader) {
  static constexpr std::array<std::string_view, 3> kFields{
      "instance_id",
      "content",
      "publish_at",
  };
  static constexpr std::array kDefaults{false, false, false};
  std::optional<core::Uuid> instance_id;
  std::optional<std::string> content;
  std::optional<std::string> publish_at;
  dto::read_struct(reader, "struct DirectorPost", kFields, kDefaults, false, [&](std::size_t i) {
    if (i == 0) {
      instance_id = core::json::read_uuid(reader);
    } else {
      (i == 1 ? content : publish_at) = reader.read_string();
    }
  });
  if (!instance_id) {
    reader.missing_field("instance_id");
  }
  if (!content) {
    reader.missing_field("content");
  }
  if (!publish_at) {
    reader.missing_field("publish_at");
  }
  return {
      .instance_id = *instance_id,
      .content = std::move(*content),
      .publish_at = std::move(*publish_at),
  };
}

// The owner's last round, none for a world that never ran.
asio::awaitable<std::expected<std::optional<core::Timestamp>, store::Error>>
last_run_at(store::Pool pool, core::Uuid owner) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row = co_await store::query_scalar<std::optional<core::Timestamp>>(
                 "SELECT last_run_at FROM engine.world_states WHERE owner_uid = $1")
                 .bind(owner)
                 .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  co_return row->value_or(std::nullopt);
}

// The data of the director's message, and whether a persona in it carries a `world`.
std::pair<core::Value, bool> director_data(const DirectorInputs& in, bool is_init) {
  bool carries_world = false;
  core::Value personas = core::Value::array();
  for (const repo::RosterEntry& entry : in.roster) {
    core::Value persona = core::Value::object();
    persona["instance_id"] = entry.instance_id.to_string();
    persona["name"] = entry.name;
    persona["personality"] =
        entry.tip_personality ? core::Value(*entry.tip_personality) : core::Value(nullptr);
    persona["profile"] = entry.art_metadata;
    if (in.recent_life) {
      core::Value events = core::Value::array();
      if (const auto life = in.recent_life->find(entry.instance_id);
          life != in.recent_life->end()) {
        for (const auto& [category, content] : life->second) {
          core::Value event = core::Value::object();
          event["category"] = category;
          event["content"] = content;
          events.push_back(std::move(event));
        }
      }
      persona["recent_life"] = std::move(events);
    }
    if (const auto background = in.backgrounds.find(entry.instance_id);
        background != in.backgrounds.end()) {
      persona["current_background"] = background->second;
    }
    if (const auto world = scene::world_line(entry.art_metadata)) {
      persona["world"] = *world;
      carries_world = true;
    }
    personas.push_back(std::move(persona));
  }
  core::Value data = core::Value::object();
  data["previous_seed"] = is_init ? core::Value(nullptr) : in.seed;
  data["personas"] = std::move(personas);
  data["recent_user_memories"] = in.memories;
  if (in.worldview) {
    data["worldview"] = *in.worldview;
  }
  return {std::move(data), carries_world};
}

// The digests and fragments a round keeps: those of the roster's personas, trimmed.
struct Script {
  core::Value digests = core::Value::object();
  std::vector<std::pair<core::Uuid, std::string>> fragments;
};

Script script_of(const std::vector<DirectorPersona>& personas,
                 const std::set<core::Uuid>& roster_ids, core::Uuid owner) {
  Script script;
  for (const DirectorPersona& persona : personas) {
    const std::string id = persona.instance_id.to_string();
    if (!roster_ids.contains(persona.instance_id)) {
      log::warn(kTarget, std::format("world: unknown instance dropped owner={} instance={}",
                                     owner.to_string(), id));
      continue;
    }
    if (const std::string_view digest = core::trim(persona.digest); !digest.empty()) {
      script.digests[id] = std::string(digest);
    }
    std::vector<std::string> fragments;
    for (const std::string& fragment : persona.script_fragments) {
      if (const std::string_view text = core::trim(fragment); !text.empty()) {
        fragments.emplace_back(text);
      }
    }
    if (fragments.size() > WORLD_FRAGMENTS_PER_PERSONA_CAP) {
      log::warn(kTarget, std::format("world: fragments truncated owner={} instance={}",
                                     owner.to_string(), id));
      fragments.resize(WORLD_FRAGMENTS_PER_PERSONA_CAP);
    }
    for (std::string& fragment : fragments) {
      script.fragments.emplace_back(persona.instance_id, std::move(fragment));
    }
  }
  return script;
}

// The backgrounds the roster's personas are in at `now`, as the payload words them.
asio::awaitable<std::expected<std::map<core::Uuid, std::string>, std::string>>
load_backgrounds(store::Pool pool, std::vector<core::Uuid> instances, core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto events =
      named("backgrounds load failed",
            co_await store::repo::events::backgrounds_at(pool, std::move(instances), now));
  if (!events) {
    co_return std::unexpected(events.error());
  }
  std::map<core::Uuid, std::string> out;
  for (const auto& [instance, event] : *events) {
    out.emplace(instance,
                std::format("{}（{}）", prompt::event_label(event.kind),
                            prompt::event_when_text(event.started_at, event.ends_at, now)));
  }
  co_return out;
}

// Everything a round reads before the call, and what it needs of that afterwards.
struct Prepared {
  DirectorInputs inputs;
  std::string worldview_hash;
  bool reset = false;
  std::optional<core::Timestamp> worldview_updated_at;
};

// The reads of a round over `roster`.
asio::awaitable<std::expected<Prepared, std::string>>
prepare(AppState state, core::Uuid owner, std::vector<repo::RosterEntry> roster) {
  const store::Pool pool = state.pool;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto worldview = named("worldview load failed", co_await repo::worldview_state(pool, owner));
  if (!worldview) {
    co_return std::unexpected(std::move(worldview.error()));
  }
  Prepared out;
  // Writing, changing, blanking or deleting the text each changes the hash, and so resets once.
  out.worldview_hash = worldview_sha256_hex(worldview->custom.value_or(""));
  out.reset = worldview->hash != out.worldview_hash;
  out.worldview_updated_at = worldview->updated_at;
  out.inputs.worldview = std::move(worldview->custom);

  if (!state.config->world.town_disabled) {
    const auto town = named("town_enabled load failed", co_await repo::town_enabled(pool, owner));
    if (!town) {
      co_return std::unexpected(town.error());
    }
    out.inputs.town = *town;
  }
  bool stories = !state.config->world.stories_disabled &&
                 state.model_config->resolve_world_stories_director().has_value();
  if (stories) {
    const auto enabled =
        named("stories_enabled load failed", co_await repo::stories_enabled(pool, owner));
    if (!enabled) {
      co_return std::unexpected(enabled.error());
    }
    stories = *enabled;
  }
  if (stories && !out.reset) {
    const auto last_run = named("world last_run load failed", co_await last_run_at(pool, owner));
    if (!last_run) {
      co_return std::unexpected(last_run.error());
    }
    const core::Timestamp since =
        *last_run ? **last_run : core::utc_now() - core::Duration::hours(24);
    auto life = named(
        "recent_life load failed",
        co_await store::repo::story::events_since(pool, owner, since, WM_STORY_EVENTS_PER_PERSONA));
    if (!life) {
      co_return std::unexpected(std::move(life.error()));
    }
    out.inputs.recent_life = std::move(*life);
  }

  // The old world's arc does not reach the first round of a new one.
  out.inputs.seed = core::Value::object();
  if (!out.reset) {
    auto seed = named("seed load failed", co_await repo::load_seed(pool, owner));
    if (!seed) {
      co_return std::unexpected(std::move(seed.error()));
    }
    if (*seed) {
      out.inputs.seed = std::move(**seed);
    }
  }
  auto memories = named("memory feedback load failed",
                        co_await repo::recent_extracted_memories(pool, owner, WORLD_FEEDBACK_K));
  if (!memories) {
    co_return std::unexpected(std::move(memories.error()));
  }
  out.inputs.memories = std::move(*memories);

  std::vector<core::Uuid> instances;
  instances.reserve(roster.size());
  for (const repo::RosterEntry& entry : roster) {
    instances.push_back(entry.instance_id);
  }
  auto backgrounds = co_await load_backgrounds(pool, std::move(instances), core::utc_now());
  if (!backgrounds) {
    co_return std::unexpected(std::move(backgrounds.error()));
  }
  out.inputs.backgrounds = std::move(*backgrounds);
  out.inputs.roster = std::move(roster);
  co_return out;
}

// The ticks: a round of each half, the stories' only when they are on.
asio::awaitable<void> run_sweeper(AppState state, ResolvedWorldDirector resolved,
                                  std::optional<ResolvedWorldStories> stories) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  // tokio takes a period it cannot add to the clock for about 30 years.
  Interval tick(executor, std::min(state.config->world.tick, config::Seconds{946'080'000}));
  for (;;) {
    co_await tick.tick();
    const auto rounds = co_await run_round(state, resolved);
    if (!rounds) {
      log::warn(kTarget,
                std::format("world: round scan failed: {}", store::to_string(rounds.error())));
    } else if (*rounds > 0) {
      log::info(kTarget, std::format("world: director rounds completed processed={}", *rounds));
    }
    if (stories) {
      const auto told = co_await story::run_stories_scan(state, *stories);
      if (!told) {
        log::warn(kTarget,
                  std::format("world: story scan failed: {}", store::to_string(told.error())));
      } else if (*told > 0) {
        log::info(kTarget, std::format("world: story rounds completed processed={}", *told));
      }
    }
  }
}

} // namespace

std::string worldview_sentence(bool has_worldview, bool carries_world,
                               std::string_view under_worldview, std::string_view clause,
                               std::string_view by_card) {
  if (!has_worldview) {
    return std::string(by_card);
  }
  if (!carries_world) {
    return std::string(under_worldview);
  }
  constexpr std::string_view kStop = "。";
  if (under_worldview.ends_with(kStop)) {
    under_worldview.remove_suffix(kStop.size());
  }
  return std::string(under_worldview) + std::string(clause);
}

std::string worldview_sha256_hex(std::string_view content) {
  std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
  SHA256(reinterpret_cast<const unsigned char*>(content.data()), content.size(), digest.data());
  std::string out;
  for (const unsigned char byte : digest) {
    out += std::format("{:02x}", byte);
  }
  return out;
}

std::optional<DirectorOutput> parse_director_output(std::string_view raw) {
  return parse_llm_json(raw, read_director_output);
}

std::string director_user_payload(const DirectorInputs& inputs) {
  const bool is_init = inputs.seed.is_object() && inputs.seed.empty();
  const auto [data, carries_world] = director_data(inputs, is_init);
  std::string out =
      is_init ? "初始化这个世界：根据下列角色设定推演他们之间的初始关系（seed），并生成当期剧本。"
              : "延续这个世界：在 previous_seed 的基础上推演关系发展，并生成当期剧本。";
  out += "\n\n";
  out += core::json::pretty_text(data);
  out += "\n\n";
  out += WORLD_DIRECTOR_RULES;
  out +=
      worldview_sentence(inputs.worldview.has_value(), carries_world, WORLD_DIRECTOR_WORLDVIEW_RULE,
                         WORLD_DIRECTOR_WORLDVIEW_CLAUSE, WORLD_DIRECTOR_CARD_WORLD_RULE);
  if (inputs.town) {
    out += WORLD_TOWN_POST_RULES;
  }
  if (inputs.recent_life) {
    out += WORLD_STORIES_WM_RULES;
  }
  if (std::ranges::any_of(inputs.roster, [&](const repo::RosterEntry& entry) {
        return inputs.backgrounds.contains(entry.instance_id);
      })) {
    out += WORLD_BACKGROUND_RULES;
  }
  return out;
}

core::Value world_director_response_format(bool town) {
  core::Value format = core::json::parse_value(R"({
    "type": "json_schema",
    "json_schema": {
      "name": "world_director_round",
      "strict": false,
      "schema": {
        "type": "object",
        "required": ["seed", "personas"],
        "properties": {
          "seed": { "type": "object" },
          "personas": {
            "type": "array",
            "items": {
              "type": "object",
              "required": ["instance_id", "digest", "script_fragments"],
              "properties": {
                "instance_id": { "type": "string" },
                "digest": { "type": "string" },
                "script_fragments": { "type": "array", "items": { "type": "string" } }
              }
            }
          }
        }
      }
    }
  })")
                           .value();
  if (town) {
    core::Value& schema = format["json_schema"]["schema"];
    schema["properties"]["posts"] = core::json::parse_value(R"({
      "type": "array",
      "items": {
        "type": "object",
        "required": ["instance_id", "content", "publish_at"],
        "properties": {
          "instance_id": { "type": "string" },
          "content": { "type": "string" },
          "publish_at": { "type": "string" }
        }
      }
    })")
                                        .value();
    schema["required"].push_back("posts");
  }
  return format;
}

std::vector<repo::PostInsert>
validate_director_posts(std::span<const core::Value> raw, const std::set<core::Uuid>& roster_ids,
                        core::Timestamp now, std::uint32_t horizon_hours, core::Uuid owner) {
  const core::Timestamp latest = now + core::Duration::hours(horizon_hours);
  const auto warn = [&owner](std::string_view message, std::string_view field = "") {
    log::warn(kTarget, std::format("{} owner={}{}", message, owner.to_string(), field));
  };
  std::vector<repo::PostInsert> out;
  for (const core::Value& entry : raw) {
    const auto post = from_value(entry, read_director_post);
    if (!post) {
      warn("world: malformed post entry dropped");
      continue;
    }
    if (!roster_ids.contains(post->instance_id)) {
      warn("world: post for unknown instance dropped",
           " instance=" + post->instance_id.to_string());
      continue;
    }
    const std::string_view content = core::trim(post->content);
    if (content.empty()) {
      warn("world: blank post content dropped");
      continue;
    }
    const auto at = core::parse_rfc3339_strict(post->publish_at);
    if (!at) {
      warn("world: unparseable publish_at dropped", " publish_at=" + post->publish_at);
      continue;
    }
    out.push_back({
        .instance_id = post->instance_id,
        .content = std::string(content),
        .scheduled_at = std::clamp(*at, now, latest),
    });
  }
  return out;
}

asio::awaitable<std::expected<void, std::string>> direct_world(AppState state,
                                                               ResolvedWorldDirector resolved,
                                                               core::Uuid owner,
                                                               core::Timestamp token) {
  const store::Pool pool = state.pool;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto roster = named("roster load failed",
                      co_await repo::list_active_roster(
                          pool, owner, static_cast<std::int64_t>(WORLD_ROSTER_CAP) + 1));
  if (!roster) {
    co_return std::unexpected(std::move(roster.error()));
  }
  if (roster->empty()) {
    // Nobody to direct: the owner is due again an interval from now.
    co_return named("mark_ran (empty roster) failed", co_await repo::mark_ran(pool, owner, token));
  }
  if (roster->size() > WORLD_ROSTER_CAP) {
    log::warn(kTarget, std::format("world: roster truncated owner={} cap={}", owner.to_string(),
                                   WORLD_ROSTER_CAP));
    roster->resize(WORLD_ROSTER_CAP);
  }
  auto prepared = co_await prepare(state, owner, std::move(*roster));
  if (!prepared) {
    co_return std::unexpected(std::move(prepared.error()));
  }
  const DirectorInputs& inputs = prepared->inputs;
  std::set<core::Uuid> roster_ids;
  for (const repo::RosterEntry& entry : inputs.roster) {
    roster_ids.insert(entry.instance_id);
  }

  auto request = world_request(resolved, resolved.director_prompt, WORLD_TASK, WORLD_AUDIT_USER,
                               director_user_payload(inputs));
  if (resolved.structured_output) {
    request.response_format = world_director_response_format(inputs.town);
  }
  const auto reply = co_await complete(state, std::move(request));
  if (!reply) {
    co_return std::unexpected(reply.error());
  }
  auto output = parse_director_output(*reply);
  if (!output) {
    co_return std::unexpected("world_director output did not parse");
  }

  Script script = script_of(output->personas, roster_ids, owner);
  std::vector<std::string> texts;
  texts.reserve(script.fragments.size());
  for (const auto& [instance, fragment] : script.fragments) {
    texts.push_back(fragment);
  }
  auto embeddings = co_await state.embed->embed_documents(std::move(texts));
  if (!embeddings) {
    co_return std::unexpected("embed_documents failed: " + to_string(embeddings.error()));
  }
  std::vector<repo::FragmentInsert> fragments;
  for (std::size_t i = 0; i < std::min(script.fragments.size(), embeddings->size()); ++i) {
    auto& [instance, content] = script.fragments[i];
    fragments.push_back({
        .instance_id = instance,
        .content = std::move(content),
        .embedding = std::move((*embeddings)[i]),
    });
  }
  std::vector<repo::PostInsert> posts;
  if (inputs.town) {
    posts = validate_director_posts(output->posts, roster_ids, core::utc_now(),
                                    resolved.interval_hours, owner);
  }
  repo::WorldRound round{
      .seed = std::move(output->seed),
      .digests = std::move(script.digests),
      .fragments = std::move(fragments),
      .posts = std::move(posts),
      .script_date = store::repo::journal::local_date(core::utc_now(), std::nullopt),
      .retention_days = resolved.retention_days,
      .worldview_hash = prepared->worldview_hash,
      .reset = prepared->reset,
      .worldview_updated_at = prepared->worldview_updated_at,
      .claimed_at = token,
  };
  co_return named("persist_round failed",
                  co_await repo::persist_round(pool, owner, std::move(round)));
}

asio::awaitable<std::expected<std::size_t, store::Error>>
run_round(AppState state, ResolvedWorldDirector resolved) {
  const store::Pool pool = state.pool;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto ensured = co_await repo::ensure_states_for_enrollments(pool);
  if (!ensured) {
    co_return std::unexpected(std::move(ensured.error()));
  }
  auto owners =
      co_await repo::claim_due(pool, std::chrono::hours(resolved.interval_hours), WORLD_CLAIM_STALE,
                               WORLD_PICK_BATCH, worldview_sha256_hex(""));
  if (!owners) {
    co_return std::unexpected(std::move(owners.error()));
  }
  std::size_t count = 0;
  for (const auto& [owner, token] : *owners) {
    const auto done = co_await direct_world(state, resolved, owner, token);
    if (done) {
      ++count;
      continue;
    }
    log::warn(kTarget, std::format("world: director round failed: {} owner={}", done.error(),
                                   owner.to_string()));
    const auto released = co_await repo::release_claim(pool, owner, token);
    if (!released) {
      log::warn(kTarget, std::format("world: release_claim failed: {} owner={}",
                                     store::to_string(released.error()), owner.to_string()));
    }
  }
  co_return count;
}

void start_sweeper(const asio::any_io_executor& executor, AppState state) {
  const config::WorldConfig& world = state.config->world;
  if (world.disabled) {
    log::info(kTarget, "world sweeper disabled (WORLD_DISABLED)");
    return;
  }
  auto resolved = state.model_config->resolve_world_director();
  if (!resolved) {
    log::info(kTarget, "world_director not configured — world sweeper inert");
    return;
  }
  if (world.tick.count() == 0) {
    log::info(kTarget, "world sweeper disabled (WORLD_TICK_SECS=0)");
    return;
  }
  log::info(kTarget,
            std::format("world sweeper starting tick_interval={}s interval_hours={} "
                        "retention_days={}",
                        world.tick.count(), resolved->interval_hours, resolved->retention_days));
  std::optional<ResolvedWorldStories> stories;
  if (world.stories_disabled) {
    log::info(kTarget, "world stories disabled (WORLD_STORIES_DISABLED)");
  } else {
    stories = state.model_config->resolve_world_stories_director();
    if (!stories) {
      log::info(kTarget, "world_stories_director not configured — stories inert");
    }
  }
  spawn(executor, run_sweeper(std::move(state), std::move(*resolved), std::move(stories)));
}

} // namespace eros::server::pipeline::world
