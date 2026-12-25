// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `prompt.rs`, the prompts of the profile and insight extraction calls and the output
// contracts they quote. `facts_user_message` is in prompt.hpp.

#include "eros/core/json.hpp"

#include <span>
#include <string>
#include <string_view>

namespace eros::server::prompt {

// The output contract of the profile rebuild: the keys the projection onto `human_insights` reads,
// and the rules for filling them. Every value is a `<…>` slot, never an example: the projection
// drops any value still shaped like a slot, and a concrete example would be copied back into real
// rows.
inline constexpr std::string_view PROFILE_REBUILD_SCHEMA = R"schema(
profile schema（真人用户画像；所有字段可选；只输出下列字段，不要新增/编造字段名）：
{
  "occupation": "<职业与工作状态，含行业、职级与日常细节>",
  "mbti_guess": "<MBTI：自报的类型原样填；否则带「像/偏」措辞的谨慎推断>",
  "love_values": "<对爱情与亲密关系的态度与期待，至多三条命题>",
  "emotional_needs": "<需要什么样的情感支持，至多三条命题>",
  "life_rhythm": "<作息与生活节奏的具体模式>",
  "interests": ["<兴趣爱好，每项一个带实际细节的具体短语>"],
  "personality_traits": ["<性格特质，每项一个带依据或情境的具体短语>"],
  "deal_breakers": ["<现实生活中无法接受的点，每项一个具体短语>"],
  "education": "<学校、专业与就读情况等教育细节>",
  "education_level": {"level": "<学历档位代码>", "status": "<学业状态代码>"},
  "family": "<家庭结构：婚育状况、家庭成员、与家人的关系>",
  "relationship_history": "<感情经历概况：过往恋情、上一段怎么结束、单身多久>",
  "social_pattern": "<社交模式：独处与聚会倾向、线上线下社交习惯>",
  "future_plans": "<近期目标、人生方向与正在筹划的事>",
  "finance_status": "<收入水平、消费习惯与经济压力>",
  "kinks": ["<性方面的具体玩法或角色设定，每项一个短语>"],
  "ideology": "<政治立场、宗教信仰与价值倾向>",
  "mental_health": "<用户自述的心理与精神健康状况>"
}
填写规范：
- schema 描述的是【真人用户】本人 —— 所有字段都指用户，绝不是 AI 伴侣。
- 账本是你掌握的关于该用户的全部信息。只填账本清楚支持的字段，没有依据就整个省略该字段，绝不猜测、外推或编造；对已支持的内容尽量写足细节与情境，用完整短语或句子，不要用单个词/标签凑数。
- 标为 transient 的事实只反映当下状态，不进任何字段；除非其出现频次标注为 repeated_across_sessions（跨会话反复出现）。
- interests、personality_traits 每项是 4~12 个汉字、带实际细节的具体短语，不要孤立的单字/双字标签。
- interests、personality_traits、deal_breakers、kinks 每个数组至多 12 项：按出现频次与新近度挑最重要的；同一数组内不要重复，也不要换措辞重复同一条。
- love_values、emotional_needs 各写成一个字符串，至多三条命题，用分号隔开。
- deal_breakers 只收现实生活中的无法接受点；对 AI 说话风格的不满、剧情中的即时反应不算。
- kinks 保留具体的玩法与角色设定，不要概括成笼统标签；证据来自角色扮演的条目，在短语里写明「角色扮演中」。
- 证据类型为 roleplay_expression 的事实只能进 kinks，不得进入其它任何字段。
- ideology 可以依据事实里呈现出的行为，措辞要留有余地；绝不依据用户是谁（年龄、性别、职业、国籍、兴趣、所用语言）推断。
- mental_health 只记用户自述，不做诊断、不下结论。
- mbti_guess：用户自报的类型原样填；没有自报时，只有当多条事实里反复出现同一类行为/表达模式，才可基于此谨慎推断，并在值里带「像/偏」措辞；不要凭一两条事实臆断。
- education 写学校、专业等具体信息；education_level 是编码对象：level 取 secondary_or_below（高中及以下）、associate（大专）、bachelor（本科）、master（硕士）、doctorate（博士）之一，status 取 enrolled（在读）、graduated（已毕业）之一；账本只支持其中一项时只写那一项，不要写这些代码之外的值。
- 只输出上表列出的字段名，不要新增、不要改名。
- 仅输出一个紧凑的 JSON 对象（不要缩进或换行），不要 markdown、不要解释；账本里没有任何可写的内容时输出 {}。
)schema";

// The output contract of the character chain. Appearance, background, personality and speech style
// are absent on purpose: their source is the persona's `system_prompt`, and an extractor that sees
// only the turn would store a paraphrase that later reads back as fact.
inline constexpr std::string_view CHARACTER_INSIGHTS_SCHEMA = R"schema(
character_insights schema（AI 角色画像；所有字段可选；只输出下列字段，不要新增/编造字段名）：
{
  "location": "string — 角色此刻/近期人在哪，写出具体场景。例：还在公司，加班到十点",
  "occupation": "string — 角色在这段关系里实际在做的工作，以对话为准；她的背景设定里的职业不算，用户给的机会或她自己提到的现职才算。例：在用户介绍的画廊做兼职策展",
  "current_situation": "string — 她最近的处境与正在经历的事，写成一两句具体总结。例：刚接了个大项目，连着两周没休息",
  "desires": "string — 她说出口的想要与期待。例：想周末两个人一起去海边，不要再改约",
  "vulnerabilities": "string — 她露出的软肋、不安、害怕的事。例：怕被丢下，所以总是先说没关系",
  "habits": "string — 她描述的作息与生活习惯，写出具体模式。例：习惯凌晨才睡，早上靠冰美式醒",
  "personal_values": "string — 她表达的在意的事与价值取向。例：把守约看得很重，讨厌临时改计划",
  "likes": ["array of strings — 她提到的喜好，每项 4~12 个汉字的具体短语，带一个实际细节。例：喜欢下雨天的味道"],
  "dislikes": ["array of strings — 她提到的厌恶，每项一个具体短语。例：讨厌被当成小孩哄"],
  "relationships": ["array of strings — 她提到的人，带关系与一个细节。例：妹妹在读高三，每周打电话催她吃饭"]
}
填写规范：
- schema 描述的是【AI 角色】本人 —— location、occupation 等都指角色，绝不是真人用户。
- 只填【角色事实】清楚支持的字段；对已支持的内容尽量写足细节与情境，用完整短语或句子，不要用单个词/标签凑数。
- 绝不虚构、外推或编造事实中没有的信息。
- 不要归纳角色的外貌、身世背景、性格特质或说话风格 —— 那些写在角色设定里，不属于本 schema，看到相关内容一律跳过。
- 只输出上表列出的字段名，不要新增、不要改名。
- 仅输出一个 JSON 对象，不要 markdown、不要解释。
)schema";

// The output contract of the user chain: what the real user has revealed in this one relationship.
inline constexpr std::string_view USER_INSIGHTS_SCHEMA = R"schema(
user_insights schema（真人用户画像；所有字段可选；只输出下列字段，不要新增/编造字段名）：
{
  "location": "string — 用户此刻/近期人在哪，写出具体场景。例：还在公司，加班到十点",
  "occupation": "string — 用户实际在做的工作，以对话为准。例：在一家做支付的公司写后端",
  "current_situation": "string — 他最近的处境与正在经历的事，写成一两句具体总结。例：刚换组，连着两周在赶版本",
  "desires": "string — 他说出口的想要与期待。例：想年底攒够假期回一趟老家",
  "vulnerabilities": "string — 他露出的软肋、不安、害怕的事。例：怕被说不够努力，所以不敢先下班",
  "habits": "string — 他描述的作息与生活习惯，写出具体模式。例：习惯半夜写代码，早上靠咖啡撑着",
  "personal_values": "string — 他表达的在意的事与价值取向。例：把说到做到看得很重，讨厌临时放鸽子",
  "likes": ["array of strings — 他提到的喜好，每项 4~12 个汉字的具体短语，带一个实际细节。例：周末喜欢去爬山"],
  "dislikes": ["array of strings — 他提到的厌恶，每项一个具体短语。例：讨厌开没有结论的会"],
  "relationships": ["array of strings — 他提到的人，带关系与一个细节。例：母亲住在老家，每周通一次电话"]
}
填写规范：
- schema 描述的是【真人用户】本人 —— location、occupation 等都指用户，绝不是 AI 角色。
- 只填【用户事实】清楚支持的字段；对已支持的内容尽量写足细节与情境，用完整短语或句子，不要用单个词/标签凑数。
- 绝不虚构、外推或编造事实中没有的信息。
- 只输出上表列出的字段名，不要新增、不要改名。
- 仅输出一个 JSON 对象，不要 markdown、不要解释。
)schema";

// The profile rebuild's single user message: the user's whole fact ledger, rendered by the caller,
// and `PROFILE_REBUILD_SCHEMA`. The model's JSON replaces the row.
std::string profile_rebuild_prompt(std::string_view ledger);

// The structuring-stage prompt of the character chain: the facts mined in the extraction stage and
// the character's existing profile (null reads as `{}`), to fill `CHARACTER_INSIGHTS_SCHEMA`.
std::string extract_character_insights_prompt(std::span<const std::string> facts,
                                              const core::Value* existing_insights);

// The same for the user chain, to fill `USER_INSIGHTS_SCHEMA`.
std::string extract_user_insights_prompt(std::span<const std::string> facts,
                                         const core::Value* existing_insights);

} // namespace eros::server::prompt
