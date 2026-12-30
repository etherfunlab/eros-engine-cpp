// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `reaction.rs`: which emoji a user may react with. Exactly one standard emoji per
// emojis 0.9.0's data, stored fully qualified, optionally narrowed by `CHAT_REACTION_EMOJI`.

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::reaction {

// An `&'static emojis::Emoji`.
class Emoji {
public:
  // The emoji's text, fully qualified.
  [[nodiscard]] std::string_view as_str() const;

  bool operator==(const Emoji&) const = default;

private:
  friend std::optional<Emoji> resolve(std::string_view s);
  friend Emoji base(Emoji e);

  explicit Emoji(std::uint16_t index) : index_(index) {}

  std::uint16_t index_;
};

// `emojis::get`: the emoji a string names, fully qualified (`❤` resolves to `❤️`); none unless the
// whole string is exactly one emoji.
std::optional<Emoji> resolve(std::string_view s);

// The emoji with its skin tone set to the default; the emoji itself when it has no skin tones.
Emoji base(Emoji e);

// A deployment's allowed range: base emoji in `CHAT_REACTION_EMOJI` order, de-duplicated. An emoji
// is allowed when its base is listed, so every skin tone of a listed emoji is.
class ReactionAllowlist {
public:
  // The variable's value. Unset, blank or only separators gives none: every standard emoji is
  // allowed. An entry that is not exactly one emoji gives the error naming it, which refuses boot.
  static std::expected<std::optional<ReactionAllowlist>, std::string>
  parse(std::optional<std::string_view> raw);

  [[nodiscard]] bool allows(Emoji e) const;
  [[nodiscard]] std::span<const std::string_view> listing() const { return bases_; }

  bool operator==(const ReactionAllowlist&) const = default;

private:
  std::vector<std::string_view> bases_;
};

enum class ReactionError : std::uint8_t { NotAnEmoji, NotAllowed };

std::string_view to_string(ReactionError error);

// The emoji `raw` is, as it is stored and returned: fully qualified, and within `allow` when a
// deployment narrows the range. The view is of a static string.
std::expected<std::string_view, ReactionError>
validate(std::string_view raw, const std::optional<ReactionAllowlist>& allow);

} // namespace eros::server::reaction
