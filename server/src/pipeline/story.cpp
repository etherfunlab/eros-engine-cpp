// SPDX-License-Identifier: MIT
#include "pipeline/story.hpp"

#include "app_state.hpp"
#include "dto.hpp"
#include "log.hpp"
#include "pipeline/scene.hpp"
#include "pipeline/signals.hpp"
#include "pipeline/world.hpp"
#include "pipeline/world_call.hpp"
#include "prompt/prompt.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/debug_str.hpp"
#include "eros/core/events.hpp"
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
#include "eros/store/repo/journal.hpp"
#include "eros/store/repo/life_choices.hpp"
#include "eros/store/repo/story.hpp"
#include "eros/store/repo/world.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace eros::server::pipeline::story {

namespace asio = boost::asio;

namespace {

namespace repo = store::repo::story;
using core::json::JsonReader;
using llm::model_config::ResolvedWorldStories;
using store::repo::life_choices::LifeChoiceKind;
using world::named;

constexpr std::string_view kTarget = "eros_engine_cpp::pipeline::story";

constexpr std::string_view STORY_TASK = "world_stories_director";
// Personas claimed per tick.
constexpr std::int64_t STORY_PICK_BATCH = 8;
// A claim older than this is a crashed worker's.
constexpr std::chrono::seconds STORY_CLAIM_STALE{1800};
constexpr std::int64_t STORY_RECENT_EVENTS = 12;
constexpr std::uint8_t STORY_CHAT_TURNS_CAP = 60;
constexpr std::int64_t STORY_LIFE_EVENTS_CAP = 30;
constexpr std::int64_t STORY_LIFE_CHOICES_CAP = 10;

// The rules every payload ends with. Rule 7, the world her life is set in, comes between them in
// one of `worldview_sentence`'s wordings.
constexpr std::string_view STORY_DIRECTOR_RULES =
    "规则：1) 用户在场：感情线应当包含用户，但用户的言行只能取自聊天记录，"
    "绝不编造用户做过的事或说过的话。2) 关系定性以聊天记录为准（例：用户明确告白且角色答应，"
    "才能视为情侣）；亲密度数值仅供参考。3) insight 是人生底座：只输出固定 schema 中的栏位，"
    "不要新增/改名。首轮先把 backstory 烤入再丰富；backstory 是 canon，不可与之冲突。"
    "每轮输出更新后的完整 insight（全量替换）。"
    "4) 经历类内容用相对时间（n年前/n个月前/n天前）和人生阶段（x岁时、上大学时）记录；"
    "每轮根据 current_time 刷新相对时间表述。"
    "5) events：当期发生的具体生活事件（工作进展、感情进展、生活进展等，类目见系统指示），"
    "每条一句、自成一体、适合单独召回；避免与近期事件重复。6) digest：1-2 句该角色当前人生近况。";
constexpr std::string_view STORY_WORLDVIEW_RULE =
    "7) 一切生活设定（职业、居所、日常事件）必须发生在 worldview 描述的世界观内，"
    "不得引入与其冲突的元素。";
constexpr std::string_view STORY_WORLDVIEW_CLAUSE =
    "；persona 的 world 是她出身的世界，与 worldview 冲突时以 worldview 为准。";
constexpr std::string_view STORY_CARD_WORLD_RULE =
    "7) 一切生活设定（职业、居所、日常事件）必须发生在 persona 的 world 里，"
    "没有 world 就发生在现代，不得引入与其冲突的元素。";
constexpr std::string_view STORY_DIRECTOR_RULES_TAIL =
    "8) life_events 与 life_choices 是引擎记录的、已经发生的事：不得改写、否认或挪动时间，"
    "也不得与 told / asked 的讲述原文矛盾；"
    "可以作为 events 与 insight 的素材展开（例：刚分手之后更新 romance_history；"
    "告白、求婚或分手之后更新 user_relationship）。current_background 是角色此刻所处的状态，"
    "会按 when 结束：digest 与 insight 不得与它矛盾；写到它时写成有终点的事（这几天在外地出差），"
    "不要写成长期状态。"
    "9) affinity_reference.relationship_status 是引擎记录的关系状态（none=引擎尚未记录，"
    "以聊天记录为准，dating=交往中，partner=伙伴，peer=同事，fwb=伙伴也是情人，"
    "situationship=同事私下交往，engaged=已订婚，ex=前任），"
    "affinity_reference.cold_war=true 表示两人正在冷战：user_relationship 不得与之矛盾。";

StoryEventOut read_story_event(JsonReader& reader) {
  static constexpr std::array<std::string_view, 2> kFields{"category", "content"};
  static constexpr std::array kDefaults{false, false};
  std::optional<std::string> category;
  std::optional<std::string> content;
  dto::read_struct(reader, "struct StoryEventOut", kFields, kDefaults, false,
                   [&](std::size_t i) { (i == 0 ? category : content) = reader.read_string(); });
  if (!category) {
    reader.missing_field("category");
  }
  if (!content) {
    reader.missing_field("content");
  }
  return {.category = std::move(*category), .content = std::move(*content)};
}

StoryOutput read_story_output(JsonReader& reader) {
  static constexpr std::array<std::string_view, 3> kFields{"insight", "digest", "events"};
  static constexpr std::array kDefaults{false, false, true};
  std::optional<repo::StoryInsight> insight;
  std::optional<std::string> digest;
  std::vector<StoryEventOut> events;
  dto::read_struct(reader, "struct StoryOutput", kFields, kDefaults, false, [&](std::size_t i) {
    if (i == 0) {
      insight = store::JsonCodec<repo::StoryInsight>::read(reader);
    } else if (i == 1) {
      digest = reader.read_string();
    } else {
      reader.begin_array("a sequence");
      while (reader.next_element()) {
        events.push_back(read_story_event(reader));
      }
    }
  });
  if (!insight) {
    reader.missing_field("insight");
  }
  if (!digest) {
    reader.missing_field("digest");
  }
  return {
      .insight = std::move(*insight),
      .digest = std::move(*digest),
      .events = std::move(events),
  };
}

core::Value category_key(core::EventKind kind) {
  core::Json out;
  to_json(out, core::category(kind));
  return out.get<std::string>();
}

// One `life_events` entry: label, category, relative time, the narration when it was told, and how
// a false alarm that is over ended.
core::Value life_event_value(const repo::StoryLifeEvent& life, core::Timestamp now) {
  const store::repo::events::EventRecord& event = life.event;
  core::Value out = core::Value::object();
  out["label"] = prompt::event_label(event.kind);
  out["category"] = category_key(event.kind);
  out["when"] = prompt::event_when_text(event.started_at, event.ends_at, now);
  if (life.told) {
    out["told"] = *life.told;
  }
  if (core::is_false_alarm(event.kind) && event.ends_at <= now) {
    out["outcome"] = "虚惊一场";
  }
  return out;
}

// How the director reads one kind of choice.
struct ChoiceWords {
  std::string_view label;
  std::string accepted;
  std::string_view declined;
  std::string_view ignored;
};

// None for a kind the director does not read.
std::optional<ChoiceWords> choice_words(const repo::StoryLifeChoice& choice) {
  const auto kind = store::repo::life_choices::LifeChoiceKind_parse(choice.choice.kind);
  if (!kind) {
    return std::nullopt;
  }
  switch (*kind) {
  case LifeChoiceKind::AskForSpace:
    return ChoiceWords{
        .label = "角色提出想先分开一阵子",
        .accepted = choice.separation_hours ? std::format("用户同意了，两人说好暂时分开 {} 小时",
                                                          *choice.separation_hours)
                                            : "用户同意了，两人说好暂时分开",
        .declined = "用户不同意分开",
        .ignored = "用户没有回应这个请求，接着说了别的，两人为此闹得不愉快",
    };
  case LifeChoiceKind::Confess:
    return ChoiceWords{
        .label = "角色向用户告白",
        .accepted = "用户答应了告白",
        .declined = "用户拒绝了告白",
        .ignored = "用户没有正面回应告白，接着说了别的",
    };
  case LifeChoiceKind::PartnerUp:
    return ChoiceWords{
        .label = "角色提出和用户结成伙伴",
        .accepted = "用户答应了，两人成了伙伴",
        .declined = "用户没有答应，两人只是同事",
        .ignored = "用户没有正面回应，接着说了别的",
    };
  case LifeChoiceKind::Propose:
    return ChoiceWords{
        .label = "角色向用户求婚",
        .accepted = "用户答应了，两人订婚了",
        .declined = "用户拒绝了求婚",
        .ignored = "用户没有正面回应求婚，接着说了别的",
    };
  case LifeChoiceKind::BreakUp:
    return ChoiceWords{
        .label = "角色提出分手",
        .accepted = "用户同意了，两人分手了",
        .declined = "用户不同意分手，两人还在冷战",
        .ignored = "用户没有正面回应，接着说了别的",
    };
  default:
    return std::nullopt;
  }
}

core::Value affinity_value(const repo::StoryAffinity& a) {
  core::Value out = core::Value::object();
  out["warmth"] = a.warmth;
  out["trust"] = a.trust;
  out["intrigue"] = a.intrigue;
  out["intimacy"] = a.intimacy;
  out["patience"] = a.patience;
  out["tension"] = a.tension;
  out["bond"] = a.bond;
  out["chemistry"] = a.chemistry;
  out["bond_label"] = core::as_key(core::BondLabel_from_score(a.bond));
  out["chemistry_label"] = core::as_key(core::ChemistryLabel_from_score(a.chemistry));
  out["relationship_status"] = a.relationship_status;
  out["cold_war"] = a.cold_war;
  return out;
}

core::Value insight_value(const repo::StoryInsight& insight) {
  core::json::StructWriter writer;
  store::JsonCodec<repo::StoryInsight>::write(writer, insight);
  return core::json::parse_value(std::as_const(writer).text()).value();
}

// The pairs as objects with these two keys.
core::Value pairs_value(const std::vector<std::tuple<std::string, std::string>>& pairs,
                        const std::string& first, const std::string& second) {
  core::Value out = core::Value::array();
  for (const auto& [a, b] : pairs) {
    core::Value pair = core::Value::object();
    pair[first] = a;
    pair[second] = b;
    out.push_back(std::move(pair));
  }
  return out;
}

// The data of the director's message.
core::Value story_data(core::Timestamp now, const repo::StoryPersona& persona,
                       const repo::StoryInsightRow& row, const StoryEvidence& evidence) {
  core::Value data = core::Value::object();
  // chrono's `to_rfc3339` writes the UTC offset as `+00:00` where `format_rfc3339` writes `Z`.
  std::string current_time = core::format_rfc3339(now);
  current_time.replace(current_time.size() - 1, 1, "+00:00");
  data["current_time"] = std::move(current_time);

  core::Value card = core::Value::object();
  card["name"] = persona.name;
  card["personality"] =
      persona.tip_personality ? core::Value(*persona.tip_personality) : core::Value(nullptr);
  card["profile"] = persona.art_metadata;
  if (const auto world = scene::world_line(persona.art_metadata)) {
    card["world"] = *world;
  }
  data["persona"] = std::move(card);

  const bool begun = row.last_run_at.has_value();
  data["current_insight"] = begun ? insight_value(row.insight) : core::Value(nullptr);
  data["current_digest"] = begun ? core::Value(row.digest) : core::Value(nullptr);
  data["recent_events"] = pairs_value(evidence.recent_events, "category", "content");
  data["affinity_reference"] =
      evidence.affinity ? affinity_value(*evidence.affinity) : core::Value(nullptr);
  data["recent_chat"] = pairs_value(evidence.chat, "用户", "角色");

  core::Value life_events = core::Value::array();
  for (const repo::StoryLifeEvent& event : evidence.life_events) {
    life_events.push_back(life_event_value(event, now));
  }
  data["life_events"] = std::move(life_events);
  // Her period has a slot of its own and is no background.
  const auto background =
      std::ranges::find_if(evidence.life_events, [now](const repo::StoryLifeEvent& life) {
        return core::slot(life.event.kind) == core::Slot::Background && life.event.ends_at > now;
      });
  data["current_background"] = background == evidence.life_events.end()
                                   ? core::Value(nullptr)
                                   : life_event_value(*background, now);
  core::Value life_choices = core::Value::array();
  for (const repo::StoryLifeChoice& choice : evidence.life_choices) {
    if (auto value = life_choice_value(choice, now)) {
      life_choices.push_back(std::move(*value));
    }
  }
  data["life_choices"] = std::move(life_choices);
  return data;
}

} // namespace

std::optional<core::Value> life_choice_value(const repo::StoryLifeChoice& choice,
                                             core::Timestamp now) {
  const auto words = choice_words(choice);
  if (!words) {
    return std::nullopt;
  }
  const std::string& status = choice.choice.status;
  std::string outcome;
  if (status == "pending") {
    outcome = choice.choice.is_pending(now) ? "还在等用户答复" : "用户一直没有答复，这件事不了了之";
  } else if (status == "accepted") {
    outcome = words->accepted;
  } else if (status == "declined") {
    outcome = words->declined;
  } else if (status == "ignored") {
    outcome = words->ignored;
  } else {
    return std::nullopt;
  }
  core::Value out = core::Value::object();
  out["label"] = words->label;
  out["when"] = std::format("{}前", prompt::span_text(now - choice.choice.asked_at));
  out["outcome"] = std::move(outcome);
  if (choice.asked) {
    out["asked"] = *choice.asked;
  }
  return out;
}

std::string story_user_payload(core::Timestamp now, const repo::StoryPersona& persona,
                               const repo::StoryInsightRow& row, const StoryEvidence& evidence,
                               const std::optional<std::string>& worldview) {
  core::Value data = story_data(now, persona, row, evidence);
  if (worldview) {
    data["worldview"] = *worldview;
  }
  std::string out = row.last_run_at
                        ? "延续这个角色的人生：在现有 insight 与近期 events 的基础上推进生活，"
                          "输出更新后的完整 insight 与当期 events。"
                        : "初始化这个角色的人生：先把 backstory 烤入 insight 底座，"
                          "再补足其余栏位的丰富度，并生成当期 events。";
  out += "\n\n";
  out += core::json::pretty_text(data);
  out += "\n\n";
  out += PERSONA_STORY_INSIGHTS_SCHEMA;
  out += '\n';
  out += STORY_DIRECTOR_RULES;
  out += world::worldview_sentence(worldview.has_value(), data["persona"].contains("world"),
                                   STORY_WORLDVIEW_RULE, STORY_WORLDVIEW_CLAUSE,
                                   STORY_CARD_WORLD_RULE);
  out += STORY_DIRECTOR_RULES_TAIL;
  return out;
}

core::Value story_response_format() {
  return core::json::parse_value(R"({
    "type": "json_schema",
    "json_schema": {
      "name": "world_stories_round",
      "strict": false,
      "schema": {
        "type": "object",
        "required": ["insight", "digest", "events"],
        "properties": {
          "insight": { "type": "object" },
          "digest": { "type": "string" },
          "events": {
            "type": "array",
            "items": {
              "type": "object",
              "required": ["category", "content"],
              "properties": {
                "category": { "type": "string" },
                "content": { "type": "string" }
              }
            }
          }
        }
      }
    }
  })")
      .value();
}

std::optional<StoryOutput> parse_story_output(std::string_view raw) {
  const auto value =
      parse_llm_json<core::Value>(raw, [](JsonReader& reader) { return reader.read_value(); });
  if (!value) {
    return std::nullopt;
  }
  if (value->is_object() && value->contains("insight") && value->at("insight").is_object()) {
    std::string unknown;
    for (const auto& [key, field] : value->at("insight").items()) {
      if (!std::ranges::contains(repo::STORY_INSIGHT_FIELDS, key)) {
        unknown += (unknown.empty() ? "" : ", ") + core::json::debug_str(key);
      }
    }
    if (!unknown.empty()) {
      log::warn(kTarget, std::format("story: unknown insight keys dropped unknown=[{}]", unknown));
    }
  }
  return world::from_value(*value, read_story_output);
}

std::vector<StoryEventOut> cap_events(const std::vector<StoryEventOut>& events,
                                      core::Uuid instance) {
  std::vector<StoryEventOut> out;
  for (const StoryEventOut& event : events) {
    const std::string_view content = core::trim(event.content);
    if (!content.empty()) {
      out.push_back({
          .category = std::string(core::trim(event.category)),
          .content = std::string(content),
      });
    }
  }
  if (out.size() > STORY_EVENTS_CAP) {
    log::warn(kTarget, std::format("story: events truncated instance={} cap={}",
                                   instance.to_string(), STORY_EVENTS_CAP));
    out.resize(STORY_EVENTS_CAP);
  }
  return out;
}

asio::awaitable<std::expected<StoryEvidence, std::string>>
load_evidence(store::Pool pool, core::Uuid owner, core::Uuid instance, std::uint32_t context_days,
              core::Timestamp now) {
  const core::Timestamp since = now - core::Duration::days(context_days);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto recent_events = named("recent events load failed",
                             co_await repo::recent_events(pool, instance, STORY_RECENT_EVENTS));
  if (!recent_events) {
    co_return std::unexpected(std::move(recent_events.error()));
  }
  auto affinity =
      named("affinity load failed", co_await repo::affinity_snapshot(pool, owner, instance));
  if (!affinity) {
    co_return std::unexpected(std::move(affinity.error()));
  }
  auto chat = named(
      "chat evidence load failed",
      co_await repo::chat_evidence(pool, owner, instance, context_days, STORY_CHAT_TURNS_CAP));
  if (!chat) {
    co_return std::unexpected(std::move(chat.error()));
  }
  auto life_events =
      named("life events load failed",
            co_await repo::life_events(pool, instance, since, now, STORY_LIFE_EVENTS_CAP));
  if (!life_events) {
    co_return std::unexpected(std::move(life_events.error()));
  }
  auto life_choices =
      named("life choices load failed",
            co_await repo::life_choices(pool, owner, instance, since, STORY_LIFE_CHOICES_CAP));
  if (!life_choices) {
    co_return std::unexpected(std::move(life_choices.error()));
  }
  co_return StoryEvidence{
      .recent_events = std::move(*recent_events),
      .affinity = std::move(*affinity),
      .chat = std::move(*chat),
      .life_events = std::move(*life_events),
      .life_choices = std::move(*life_choices),
  };
}

asio::awaitable<std::expected<void, std::string>>
direct_story(AppState state, ResolvedWorldStories resolved, core::Uuid instance, core::Uuid owner,
             core::Timestamp token) {
  const store::Pool pool = state.pool;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto persona =
      named("persona load failed", co_await repo::instance_persona(pool, instance));
  if (!persona) {
    co_return std::unexpected(persona.error());
  }
  if (!*persona) {
    // Gone between the claim and the read: due again an interval from now.
    co_return named("mark_ran (gone) failed", co_await repo::mark_ran(pool, instance, token));
  }
  const auto row = named("insight load failed", co_await repo::load_insight_row(pool, instance));
  if (!row) {
    co_return std::unexpected(row.error());
  }
  if (!*row) {
    co_return std::unexpected("story row missing after claim");
  }
  const auto worldview =
      named("worldview load failed", co_await store::repo::world::worldview_state(pool, owner));
  if (!worldview) {
    co_return std::unexpected(worldview.error());
  }
  const core::Timestamp now = core::utc_now();
  const auto evidence = co_await load_evidence(pool, owner, instance, resolved.context_days, now);
  if (!evidence) {
    co_return std::unexpected(evidence.error());
  }

  auto request =
      world::world_request(resolved, resolved.director_prompt, STORY_TASK, STORY_AUDIT_USER,
                           story_user_payload(now, **persona, **row, *evidence, worldview->custom));
  if (resolved.structured_output) {
    request.response_format = story_response_format();
  }
  const auto reply = co_await world::complete(state, std::move(request));
  if (!reply) {
    co_return std::unexpected(reply.error());
  }
  auto output = parse_story_output(*reply);
  if (!output) {
    co_return std::unexpected("world_stories_director output did not parse");
  }

  std::vector<StoryEventOut> events = cap_events(output->events, instance);
  std::vector<std::string> texts;
  texts.reserve(events.size());
  for (const StoryEventOut& event : events) {
    texts.push_back(event.content);
  }
  // No request goes out without a text.
  auto embeddings = co_await state.embed->embed_documents(std::move(texts));
  if (!embeddings) {
    co_return std::unexpected("embed_documents failed: " + to_string(embeddings.error()));
  }
  std::vector<repo::StoryEventInsert> inserts;
  for (std::size_t i = 0; i < std::min(events.size(), embeddings->size()); ++i) {
    inserts.push_back({
        .category = std::move(events[i].category),
        .content = std::move(events[i].content),
        .embedding = std::move((*embeddings)[i]),
    });
  }
  repo::StoryRound round{
      .insight = std::move(output->insight),
      .digest = std::string(core::trim(output->digest)),
      .events = std::move(inserts),
      .story_date = store::repo::journal::local_date(core::utc_now(), std::nullopt),
      .retention_days = resolved.retention_days,
      .claimed_at = token,
  };
  co_return named("story persist_round failed",
                  co_await repo::persist_round(pool, instance, owner, std::move(round)));
}

asio::awaitable<std::expected<std::size_t, store::Error>>
run_stories_scan(AppState state, ResolvedWorldStories resolved) {
  const store::Pool pool = state.pool;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto ensured =
      co_await repo::ensure_insight_rows(pool, static_cast<std::int64_t>(world::WORLD_ROSTER_CAP));
  if (!ensured) {
    co_return std::unexpected(std::move(ensured.error()));
  }
  auto claimed =
      co_await repo::claim_due(pool, std::chrono::hours(resolved.interval_hours), STORY_CLAIM_STALE,
                               std::chrono::hours(resolved.active_window_hours), STORY_PICK_BATCH);
  if (!claimed) {
    co_return std::unexpected(std::move(claimed.error()));
  }
  std::size_t count = 0;
  for (const auto& [instance, owner, token] : *claimed) {
    const auto done = co_await direct_story(state, resolved, instance, owner, token);
    if (done) {
      ++count;
      continue;
    }
    log::warn(kTarget, std::format("story: round failed: {} owner={} instance={}", done.error(),
                                   owner.to_string(), instance.to_string()));
    const auto released = co_await repo::release_claim(pool, instance, token);
    if (!released) {
      log::warn(kTarget, std::format("story: release_claim failed: {} instance={}",
                                     store::to_string(released.error()), instance.to_string()));
    }
  }
  co_return count;
}

} // namespace eros::server::pipeline::story
