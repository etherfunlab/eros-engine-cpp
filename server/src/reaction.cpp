// SPDX-License-Identifier: MIT
#include "reaction.hpp"

#include "eros/core/debug_str.hpp"
#include "eros/core/text.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::reaction {
namespace {

#include "emoji_table.inc"

// The position of `s` in `texts`, which is sorted by bytes.
template <std::size_t N>
std::optional<std::size_t> find(const std::array<std::string_view, N>& texts, std::string_view s) {
  const auto it = std::ranges::lower_bound(texts, s);
  if (it == texts.end() || *it != s) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(it - texts.begin());
}

} // namespace

std::string_view Emoji::as_str() const { return EMOJI_TEXTS.at(index_); }

std::optional<Emoji> resolve(std::string_view s) {
  if (const auto at = find(EMOJI_TEXTS, s)) {
    return Emoji(static_cast<std::uint16_t>(*at));
  }
  if (const auto at = find(ALIAS_TEXTS, s)) {
    return Emoji(ALIAS_EMOJIS.at(*at));
  }
  return std::nullopt;
}

Emoji base(Emoji e) { return Emoji(EMOJI_BASES.at(e.index_)); }

std::expected<std::optional<ReactionAllowlist>, std::string>
ReactionAllowlist::parse(std::optional<std::string_view> raw) {
  ReactionAllowlist out;
  for (const auto piece : std::views::split(raw.value_or(""), ',')) {
    const std::string_view entry = core::trim(std::string_view(piece.begin(), piece.end()));
    if (entry.empty()) {
      continue;
    }
    const auto e = resolve(entry);
    if (!e) {
      return std::unexpected(std::format("CHAT_REACTION_EMOJI: {} is not a single standard emoji",
                                         core::json::debug_str(entry)));
    }
    const std::string_view b = base(*e).as_str();
    if (!std::ranges::contains(out.bases_, b)) {
      out.bases_.push_back(b);
    }
  }
  if (out.bases_.empty()) {
    return std::nullopt;
  }
  return out;
}

bool ReactionAllowlist::allows(Emoji e) const {
  return std::ranges::contains(bases_, base(e).as_str());
}

std::string_view to_string(ReactionError error) {
  switch (error) {
  case ReactionError::NotAnEmoji:
    return "emoji must be exactly one standard emoji";
  case ReactionError::NotAllowed:
    break;
  }
  return "emoji is not allowed on this deployment";
}

std::expected<std::string_view, ReactionError>
validate(std::string_view raw, const std::optional<ReactionAllowlist>& allow) {
  const auto e = resolve(raw);
  if (!e) {
    return std::unexpected(ReactionError::NotAnEmoji);
  }
  if (allow && !allow->allows(*e)) {
    return std::unexpected(ReactionError::NotAllowed);
  }
  return e->as_str();
}

} // namespace eros::server::reaction
