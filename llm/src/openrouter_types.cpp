// SPDX-License-Identifier: MIT
#include "eros/llm/openrouter_types.hpp"

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
#include "eros/llm/failure.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::openrouter {

std::string clean_response(std::string_view raw) {
  std::string_view s = core::trim(raw);

  // Remove a leading ```...``` fence if present.
  if (s.starts_with("```")) {
    const std::string_view stripped = s.substr(3);
    // Drop the language tag if any (e.g. ```text).
    const std::size_t newline = stripped.find('\n');
    const std::string_view after_lang =
        newline == std::string_view::npos ? stripped : stripped.substr(newline + 1);
    const std::size_t fence = after_lang.rfind("```");
    s = core::trim(fence == std::string_view::npos ? after_lang : after_lang.substr(0, fence));
  }

  // Strip surrounding quotes ("reply" or 「reply」).
  s = core::trim_matches(core::trim(s), [](char32_t c) { return c == U'"'; });
  s = core::trim_matches(s, [](char32_t c) { return c == U'「' || c == U'」'; });

  return std::string{s};
}

void to_json(core::Json& j, const ChatMessage& value) {
  j = core::Json::object();
  j["role"] = value.role;
  j["content"] = value.content;
}

void from_json(const core::Json& j, ChatMessage& value) {
  value = core::detail::read_struct(j, [](core::detail::Fields& fields) {
    return ChatMessage{
        .role = fields.required<std::string>("role"),
        .content = fields.required<std::string>("content"),
    };
  });
}

void from_json(const core::Json& j, ChatResponse& value) {
  value = core::detail::read_struct(j, [](core::detail::Fields& fields) {
    return ChatResponse{
        .reply = fields.required<std::string>("reply"),
        .generation_id = fields.option<std::string>("generation_id"),
        .model = fields.option<std::string>("model"),
        .served_hop = fields.defaulted_option<std::string>("served_hop"),
        .usage = fields.option<core::Value>("usage"),
        .finish_reason = fields.option<std::string>("finish_reason"),
        .failures = fields.defaulted<std::vector<failure::AttemptFailure>>("failures", {}),
    };
  });
}

void to_json(core::Json& j, const UsageBlock& value) {
  j = core::Json::object();
  j["prompt_tokens"] = value.prompt_tokens;
  j["completion_tokens"] = value.completion_tokens;
  j["total_tokens"] = value.total_tokens;
  if (value.cost) {
    j["cost"] = *value.cost;
  }
}

void from_json(const core::Json& j, UsageBlock& value) {
  value = core::detail::read_struct(j, [](core::detail::Fields& fields) {
    return UsageBlock{
        .prompt_tokens = fields.defaulted<std::uint64_t>("prompt_tokens", 0),
        .completion_tokens = fields.defaulted<std::uint64_t>("completion_tokens", 0),
        .total_tokens = fields.defaulted<std::uint64_t>("total_tokens", 0),
        .cost = fields.defaulted_option<double>("cost"),
    };
  });
}

} // namespace eros::llm::openrouter
