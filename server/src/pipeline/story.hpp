// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/story.rs`: the stories director, the second half of the world tick. For each
// persona it claims, one structured round reads her card, her life so far, her recent events and
// the chat, and answers with her whole life base, a digest and the events of the period, each
// stored with its embedding.

#include "app_state.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/story.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace eros::server::pipeline::story {

// The provider's `user` of the stories' calls.
inline constexpr std::string_view STORY_AUDIT_USER = "11111111-1111-1111-1111-111111111113";
// Events taken from one round.
inline constexpr std::size_t STORY_EVENTS_CAP = 6;

// The life base as the prompt describes it: the fields of `STORY_INSIGHT_FIELDS`, no others.
inline constexpr std::string_view PERSONA_STORY_INSIGHTS_SCHEMA = R"(
persona_story_insights schema（角色人生底座；所有字段可选；只输出下列字段，不要新增/编造字段名）：
{
  "city": "string — 角色常住城市，写出具体地点与生活痕迹",
  "location": "string — 此刻/近期所在地（出差、旅行），仅当明显不同于常住城市才填",
  "hometown": "string — 老家 / 出生成长地",
  "nationality": "string — 国籍/地区身份",
  "occupation": "string — 当前职业与工作状态，写出行业/日常细节",
  "mbti_guess": "string — MBTI（角色自认或由性格推断，带推测措辞）",
  "love_values": "string — 对爱情/亲密关系的态度与期待，一两句具体总结",
  "emotional_needs": "string — 角色需要什么样的情感支持",
  "life_rhythm": "string — 作息与生活节奏的具体模式",
  "education": "string — 教育背景：学历/学校/专业",
  "family": "string — 家庭结构：成员、婚育状况概况",
  "relationship_history": "string — 感情经历概况：过往恋情、单身多久等，一两句总结",
  "social_pattern": "string — 社交模式：独处/聚会倾向、朋友圈子状态",
  "future_plans": "string — 近期目标、人生方向、正在筹划的事",
  "finance_status": "string — 收入水平/消费习惯/经济压力",
  "interests": ["array of strings — 兴趣爱好，每项 4~12 个汉字的具体短语"],
  "personality_traits": ["array of strings — 性格特质，每项带依据/情境"],
  "preferred_gender": "string — 感情上偏好的对象性别",
  "age_min": 0,
  "age_max": 0,
  "deal_breakers": ["array of strings — 感情里无法接受的点"],
  "work_history": "string — 工作经历：历任工作与转折，用相对时间/人生阶段锚定（如「3年前」「上大学时」）",
  "romance_history": "string — 感情史：过往恋情如何开始与结束，用相对时间锚定",
  "family_of_origin": "string — 与原生家庭的关系：现状与渊源，不只写结构",
  "user_relationship": "string — 与用户的当前关系状态；必须以聊天记录为据（规则 2），不可臆测升级"
}
)";

struct StoryEventOut {
  std::string category;
  std::string content;

  bool operator==(const StoryEventOut&) const = default;
};

struct StoryOutput {
  store::repo::story::StoryInsight insight;
  std::string digest;
  std::vector<StoryEventOut> events;

  bool operator==(const StoryOutput&) const = default;
};

// What a round reads besides the persona, her story row and the worldview.
struct StoryEvidence {
  std::vector<std::tuple<std::string, std::string>> recent_events;
  std::optional<store::repo::story::StoryAffinity> affinity;
  // The user's line and hers.
  std::vector<std::tuple<std::string, std::string>> chat;
  std::vector<store::repo::story::StoryLifeEvent> life_events;
  std::vector<store::repo::story::StoryLifeChoice> life_choices;
};

// One `life_choices` entry; none for a kind or a status the director does not read.
std::optional<core::Value> life_choice_value(const store::repo::story::StoryLifeChoice& choice,
                                             core::Timestamp now);

// The director's user message: a header, the data as JSON, the schema and the rules.
std::string story_user_payload(core::Timestamp now, const store::repo::story::StoryPersona& persona,
                               const store::repo::story::StoryInsightRow& row,
                               const StoryEvidence& evidence,
                               const std::optional<std::string>& worldview);

// The `response_format` of a round.
core::Value story_response_format();

// The answer as JSON, whole or its first `{…}` block; none when it does not hold a round. Unknown
// insight keys are logged and dropped.
std::optional<StoryOutput> parse_story_output(std::string_view raw);

// The events trimmed, those without content dropped, and at most `STORY_EVENTS_CAP` of them.
std::vector<StoryEventOut> cap_events(const std::vector<StoryEventOut>& events,
                                      core::Uuid instance);

// The round's reads, the life events and choices those of the `context_days` before `now`.
boost::asio::awaitable<std::expected<StoryEvidence, std::string>>
load_evidence(store::Pool pool, core::Uuid owner, core::Uuid instance, std::uint32_t context_days,
              core::Timestamp now);

// One persona's round, `token` being the claim it holds. On an error nothing was stored, and the
// caller gives the claim back.
boost::asio::awaitable<std::expected<void, std::string>>
direct_story(AppState state, llm::model_config::ResolvedWorldStories resolved, core::Uuid instance,
             core::Uuid owner, core::Timestamp token);

// The story half of a tick: rows for new personas, a claim of what is due, and a round for each.
// The rounds that ended well.
boost::asio::awaitable<std::expected<std::size_t, store::Error>>
run_stories_scan(AppState state, llm::model_config::ResolvedWorldStories resolved);

} // namespace eros::server::pipeline::story
