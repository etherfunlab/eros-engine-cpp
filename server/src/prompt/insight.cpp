// SPDX-License-Identifier: MIT
// Upstream's `prompt.rs`, the prompts of the profile and insight extraction calls.
#include "prompt/insight.hpp"

#include "eros/core/json_struct_write.hpp"

#include <span>
#include <string>
#include <string_view>

namespace eros::server::prompt {

namespace {

// The facts, one bullet each.
std::string bullets(std::span<const std::string> facts) {
  std::string out;
  for (const std::string& fact : facts) {
    if (!out.empty()) {
      out += '\n';
    }
    out += "- " + fact;
  }
  return out;
}

std::string existing_text(const core::Value* existing_insights) {
  return existing_insights == nullptr ? "{}" : core::json::pretty_text(*existing_insights);
}

} // namespace

std::string profile_rebuild_prompt(std::string_view ledger) {
  std::string out = "以下是【真人用户】的完整证据账本，按领域分组（## "
                    "领域）；每行是一条事实，附证据类型、持久性、出现频次与最近出现日期：\n";
  out += ledger;
  out += "\n"
         "\n"
         "请只根据上方账本，填充以下 schema 中账本能支持的字段。schema "
         "描述的是【真人用户】本人，绝不是 AI 伴侣：\n";
  out += PROFILE_REBUILD_SCHEMA;
  return out;
}

std::string extract_character_insights_prompt(std::span<const std::string> facts,
                                              const core::Value* existing_insights) {
  std::string out = "以下是从对话中提取的【AI 角色】事实：\n";
  out += bullets(facts);
  out += "\n"
         "\n"
         "现有的角色画像（character_"
         "insights，供参考；如新事实能让某个已有字段更完整或更准确，请输出更新后的完整版本覆盖旧值"
         "，不要因为字段已存在就跳过或原样重复）：\n";
  out += existing_text(existing_insights);
  out += "\n"
         "\n"
         "请根据上方的【角色事实】，填充以下 schema 中你有信心的字段。schema 描述的是【AI "
         "角色】本人——location、occupation 等都指角色，绝不是真人用户：\n";
  out += CHARACTER_INSIGHTS_SCHEMA;
  out += "\n"
         "\n"
         "仅输出 JSON，不要任何解释。";
  return out;
}

std::string extract_user_insights_prompt(std::span<const std::string> facts,
                                         const core::Value* existing_insights) {
  std::string out = "以下是从对话中提取的【真人用户】事实：\n";
  out += bullets(facts);
  out += "\n"
         "\n"
         "现有的用户画像（user_"
         "insights，供参考；如新事实能让某个已有字段更完整或更准确，请输出更新后的完整版本覆盖旧值"
         "，不要因为字段已存在就跳过或原样重复）：\n";
  out += existing_text(existing_insights);
  out += "\n"
         "\n"
         "请根据上方的【用户事实】，填充以下 schema 中你有信心的字段。schema "
         "描述的是【真人用户】本人——location、occupation 等都指用户，绝不是 AI 角色：\n";
  out += USER_INSIGHTS_SCHEMA;
  out += "\n"
         "\n"
         "仅输出 JSON，不要任何解释。";
  return out;
}

} // namespace eros::server::prompt
