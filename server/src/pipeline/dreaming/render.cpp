// SPDX-License-Identifier: MIT
#include "pipeline/dreaming/render.hpp"

#include "prompt/action.hpp"
#include "prompt/prompt.hpp"

#include "eros/core/text.hpp"
#include "eros/core/types.hpp"
#include "eros/core/tz.hpp"
#include "eros/store/repo/episode.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::pipeline::dreaming {

namespace {

using store::repo::episode::ScanRow;

// The action is the plain one: a memory keeps the activity, not how undressed the two were.
std::string user_text(const ScanRow& row) {
  const auto action = prompt::action_from_metadata(&row.metadata);
  if (!action) {
    return row.content;
  }
  std::string text = prompt::user_text_with_action(&*action, std::nullopt, row.content);
  if (const auto response = prompt::action_response_from_metadata(&row.metadata)) {
    text += " " + prompt::action_outcome(*action, std::nullopt, *response);
  }
  return text;
}

// `collapse_spaces`: runs of ASCII spaces as one, the ends trimmed.
std::string collapse_spaces(std::string_view text) {
  std::string out;
  for (const char c : text) {
    if (c != ' ' || !out.ends_with(' ')) {
      out += c;
    }
  }
  return std::string(core::trim(out));
}

} // namespace

std::string strip_audio_tags(std::string_view text) {
  std::string out;
  bool stripped = false;
  std::string_view rest = text;
  for (std::size_t open = rest.find('['); open != std::string_view::npos; open = rest.find('[')) {
    const std::string_view after = rest.substr(open + 1);
    const std::size_t close = after.find(']');
    const bool tag = close != std::string_view::npos && close > 0 &&
                     std::ranges::all_of(after.substr(0, close),
                                         [](char c) { return (c >= 'a' && c <= 'z') || c == ' '; });
    if (tag) {
      out += rest.substr(0, open);
      rest = after.substr(close + 1);
      stripped = true;
    } else {
      out += rest.substr(0, open + 1);
      rest = after;
    }
  }
  if (!stripped) {
    return std::string(text);
  }
  out += rest;
  return collapse_spaces(out);
}

std::vector<std::string> render_transcript(std::span<const ScanRow> rows,
                                           const core::tz::Zone& tz) {
  std::vector<std::string> lines;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const ScanRow& row = rows[i];
    const bool user = row.role == "user";
    std::string text = row.content;
    if (user) {
      text = user_text(row);
    } else if (row.channel == "voice") {
      text = strip_audio_tags(row.content);
    }
    if (core::trim(text).empty()) {
      continue;
    }
    const core::tz::LocalTime local = tz.at(row.sent_at);
    lines.push_back(std::format("[#{} {} {:02}:{:02}] {}：{}", i + 1, prompt::ymd(local),
                                local.hour, local.minute, user ? "用户" : "AI", text));
  }
  return lines;
}

} // namespace eros::server::pipeline::dreaming
