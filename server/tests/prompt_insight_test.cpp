// SPDX-License-Identifier: MIT
// Upstream's tests of the profile and insight extraction prompts (`prompt.rs`).
#include "prompt/insight.hpp"
#include "support/prompt_fixtures.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace eros::server::testing;
namespace prompt = eros::server::prompt;
using prompt::PROFILE_REBUILD_SCHEMA;

// `(key, value text)` for every top-level line of the schema block: a two-space indent, then
// `"key": <value>`.
std::vector<std::pair<std::string_view, std::string_view>> profile_schema_entries() {
  std::vector<std::pair<std::string_view, std::string_view>> out;
  std::string_view rest = PROFILE_REBUILD_SCHEMA;
  while (!rest.empty()) {
    const std::size_t end = std::min(rest.find('\n'), rest.size());
    std::string_view line = rest.substr(0, end);
    rest.remove_prefix(std::min(end + 1, rest.size()));
    if (!line.starts_with("  \"")) {
      continue;
    }
    line.remove_prefix(3);
    if (const std::size_t at = line.find("\": "); at != std::string_view::npos) {
      out.emplace_back(line.substr(0, at), line.substr(at + 3));
    }
  }
  return out;
}

constexpr std::array<std::string_view, 10> INSIGHT_FIELDS = {
    "location",        "occupation",    "current_situation", "desires",
    "vulnerabilities", "habits",        "personal_values",   "likes",
    "dislikes",        "relationships",
};

} // namespace

TEST_CASE("prompt_insight::profile_rebuild_prompt_contains_ledger_and_schema") {
  const std::string_view ledger = "## career\n- 用户做后端开发（explicit_statement，stable）";
  const std::string p = prompt::profile_rebuild_prompt(ledger);
  CHECK(p == cat({"以下是【真人用户】的完整证据账本，按领域分组（## 领域）；每行是一条事实，"
                  "附证据类型、持久性、出现频次与最近出现日期：\n",
                  ledger,
                  "\n\n请只根据上方账本，填充以下 schema 中账本能支持的字段。"
                  "schema 描述的是【真人用户】本人，绝不是 AI 伴侣：\n",
                  PROFILE_REBUILD_SCHEMA}));
}

TEST_CASE("prompt_insight::profile_rebuild_schema_caps_arrays_and_asks_compact_json") {
  // 12 is the store's `PROFILE_LIST_MAX_ITEMS`.
  CHECK(contains(PROFILE_REBUILD_SCHEMA, "至多 12 项"));
  CHECK(contains(PROFILE_REBUILD_SCHEMA, "不要重复"));
  CHECK(contains(PROFILE_REBUILD_SCHEMA, "紧凑"));
}

TEST_CASE("prompt_insight::profile_rebuild_schema_has_no_copyable_examples") {
  for (const std::string_view marker : {"例：", "例:", "深圳"}) {
    CHECK(count(PROFILE_REBUILD_SCHEMA, marker) == 0);
  }
  const auto entries = profile_schema_entries();
  CHECK(entries.size() == 18);
  for (const auto& [key, value] : entries) {
    // Quoted segments sit between a pair of quotes; only the object keys of `education_level` may
    // be bare words, everything else is a slot.
    std::size_t open = value.find('"');
    while (open != std::string_view::npos) {
      const std::size_t close = value.find('"', open + 1);
      REQUIRE(close != std::string_view::npos);
      const std::string_view seg = value.substr(open + 1, close - open - 1);
      CHECK((seg == "level" || seg == "status" || (seg.starts_with('<') && seg.ends_with('>'))));
      open = value.find('"', close + 1);
    }
  }
}

TEST_CASE("prompt_insight::profile_rebuild_schema_lists_exactly_the_2_0_keys") {
  std::vector<std::string_view> keys;
  for (const auto& [key, value] : profile_schema_entries()) {
    keys.push_back(key);
  }
  std::vector<std::string_view> want = {
      "occupation",
      "mbti_guess",
      "love_values",
      "emotional_needs",
      "life_rhythm",
      "interests",
      "personality_traits",
      "deal_breakers",
      "education",
      "education_level",
      "family",
      "relationship_history",
      "social_pattern",
      "future_plans",
      "finance_status",
      "kinks",
      "ideology",
      "mental_health",
  };
  std::ranges::sort(keys);
  std::ranges::sort(want);
  CHECK(keys == want);
  for (const std::string_view gone : {
           "matching_preferences",
           "preferred_gender",
           "age_range",
           "city",
           "location",
           "hometown",
           "nationality",
       }) {
    CHECK(count(PROFILE_REBUILD_SCHEMA, cat({"\"", gone, "\""})) == 0);
  }
}

TEST_CASE("prompt_insight::profile_rebuild_schema_codes_match_store_enums") {
  // The store's `EDUCATION_LEVELS` and `EDUCATION_STATUSES`.
  for (const std::string_view code : {
           "secondary_or_below",
           "associate",
           "bachelor",
           "master",
           "doctorate",
           "enrolled",
           "graduated",
       }) {
    CHECK(contains(PROFILE_REBUILD_SCHEMA, code));
  }
}

// The whole text, then what upstream's `character_prompt_*` tests check of the schema.
TEST_CASE("prompt_insight::character_prompt_renders_facts_existing_profile_and_schema") {
  const std::vector<std::string> facts = {"角色说她今天在公司加班到十点", "角色想去海边"};
  const auto existing = jv(R"({"location": "公司", "likes": ["雨天", "猫"]})");
  CHECK(prompt::extract_character_insights_prompt(facts, &existing) ==
        cat({"以下是从对话中提取的【AI 角色】事实：\n"
             "- 角色说她今天在公司加班到十点\n- 角色想去海边\n\n"
             "现有的角色画像（character_insights，供参考；如新事实能让某个已有字段更完整或更准确，"
             "请输出更新后的完整版本覆盖旧值，不要因为字段已存在就跳过或原样重复）：\n"
             "{\n  \"likes\": [\n    \"雨天\",\n    \"猫\"\n  ],\n  \"location\": \"公司\"\n}\n\n"
             "请根据上方的【角色事实】，填充以下 schema 中你有信心的字段。"
             "schema 描述的是【AI 角色】本人——location、occupation 等都指角色，绝不是真人用户：\n",
             prompt::CHARACTER_INSIGHTS_SCHEMA, "\n\n仅输出 JSON，不要任何解释。"}));

  const std::string bare = prompt::extract_character_insights_prompt({}, nullptr);
  CHECK(contains(bare, "）：\n{}\n\n请根据"));
  CHECK(contains(bare, "character_insights schema"));
  for (const std::string_view field : INSIGHT_FIELDS) {
    CHECK(contains(bare, field));
  }
  CHECK(contains(bare, "外貌"));
  CHECK(contains(bare, "角色设定"));
}

TEST_CASE("prompt_insight::user_insights_prompt_renders_facts_existing_profile_and_schema") {
  const std::vector<std::string> facts = {"用户说他在深圳南山上班", "用户想年底请长假"};
  const auto existing = jv(R"({"location": "深圳南山"})");
  CHECK(prompt::extract_user_insights_prompt(facts, &existing) ==
        cat({"以下是从对话中提取的【真人用户】事实：\n"
             "- 用户说他在深圳南山上班\n- 用户想年底请长假\n\n"
             "现有的用户画像（user_insights，供参考；如新事实能让某个已有字段更完整或更准确，"
             "请输出更新后的完整版本覆盖旧值，不要因为字段已存在就跳过或原样重复）：\n"
             "{\n  \"location\": \"深圳南山\"\n}\n\n"
             "请根据上方的【用户事实】，填充以下 schema 中你有信心的字段。"
             "schema 描述的是【真人用户】本人——location、occupation 等都指用户，绝不是 AI 角色：\n",
             prompt::USER_INSIGHTS_SCHEMA, "\n\n仅输出 JSON，不要任何解释。"}));

  const std::string bare = prompt::extract_user_insights_prompt({}, nullptr);
  CHECK(contains(bare, "）：\n{}\n\n请根据"));
  for (const std::string_view field : INSIGHT_FIELDS) {
    CHECK(contains(bare, field));
  }
}
