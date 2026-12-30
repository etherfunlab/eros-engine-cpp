// SPDX-License-Identifier: MIT
#include "prompt/relationship_context.hpp"

#include "prompt/prompt.hpp"

#include "eros/core/text.hpp"

namespace eros::server::relationship_context {

namespace {

std::string join_lines(const std::optional<std::string>& arc, const std::vector<std::string>& a,
                       const std::vector<std::string>& b, const std::vector<std::string>& c) {
  std::string text;
  bool first = true;
  const auto put = [&text, &first](const std::string& line) {
    if (!first) {
      text += '\n';
    }
    text += line;
    first = false;
  };
  if (arc) {
    put(*arc);
  }
  for (const auto* lines : {&a, &b, &c}) {
    for (const std::string& line : *lines) {
      put(line);
    }
  }
  return text;
}

} // namespace

std::optional<std::string> render_shared_memories(const RelationshipContext* ctx,
                                                  std::span<const std::string> raw,
                                                  const core::tz::Zone& date_tz,
                                                  std::size_t budget) {
  if (ctx == nullptr || (!ctx->arc && ctx->episodes.empty() && ctx->journal_hits.empty())) {
    return std::nullopt;
  }
  std::optional<std::string> arc;
  if (ctx->arc) {
    std::vector<std::string_view> parts;
    for (const std::string_view part :
         {std::string_view{ctx->arc->opening}, std::string_view{ctx->arc->arc}}) {
      if (!core::trim(part).empty()) {
        parts.push_back(part);
      }
    }
    if (!parts.empty()) {
      arc = std::string{parts[0]};
      for (std::size_t i = 1; i < parts.size(); ++i) {
        *arc += '\n';
        *arc += parts[i];
      }
    }
  }
  std::vector<std::string> episodes;
  episodes.reserve(ctx->episodes.size());
  for (const auto& e : ctx->episodes) {
    episodes.push_back("- " + prompt::ymd(date_tz.at(e.started_at)) + "：" + e.summary);
  }
  std::vector<std::string> journal;
  journal.reserve(ctx->journal_hits.size());
  for (const auto& j : ctx->journal_hits) {
    const std::string_view mark = j.realm == "roleplay" ? "（扮演）" : "";
    journal.push_back("- " + j.occurred_on.to_string() + std::string{mark} + "：" + j.summary);
  }
  std::vector<std::string> rows;
  rows.reserve(raw.size());
  for (const std::string& f : raw) {
    rows.push_back("- " + f);
  }

  while (true) {
    std::string text = join_lines(arc, episodes, journal, rows);
    if (core::char_count(text) <= budget) {
      if (text.empty()) {
        return std::nullopt;
      }
      return text;
    }
    if (!episodes.empty()) {
      episodes.erase(episodes.begin());
    } else if (!rows.empty()) {
      rows.pop_back();
    } else if (!journal.empty()) {
      journal.pop_back();
    } else {
      // Only the arc is left.
      return text;
    }
  }
}

} // namespace eros::server::relationship_context
