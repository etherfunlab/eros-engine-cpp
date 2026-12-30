// SPDX-License-Identifier: MIT
// Upstream's `reaction.rs` tests for `resolve`, `base`, `ReactionAllowlist` and `validate`, over
// the table tools/emoji-golden writes from emojis 0.9.0.
#include "reaction.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>
#include <utility>

namespace {

using eros::server::reaction::base;
using eros::server::reaction::Emoji;
using eros::server::reaction::ReactionAllowlist;
using eros::server::reaction::ReactionError;
using eros::server::reaction::resolve;
using eros::server::reaction::validate;

// `resolve(s).map(|e| e.as_str())`.
std::optional<std::string_view> resolved(std::string_view s) {
  const auto e = resolve(s);
  return e ? std::optional{e->as_str()} : std::nullopt;
}

// The emoji `s` names; fails the test when it names none.
Emoji emoji(std::string_view s) {
  const auto e = resolve(s);
  if (!e) {
    FAIL("not an emoji");
  }
  return *e;
}

// The allowlist `raw` parses to; fails the test when it is refused or empty.
ReactionAllowlist allowlist(std::string_view raw) {
  auto parsed = ReactionAllowlist::parse(raw);
  if (!parsed || !*parsed) {
    FAIL("no allowlist");
  }
  return std::move(**parsed);
}

// Whether `raw` parses to no allowlist.
bool allows_all(std::optional<std::string_view> raw) {
  const auto parsed = ReactionAllowlist::parse(raw);
  return parsed.has_value() && !parsed->has_value();
}

} // namespace

TEST_CASE("reaction::resolve_accepts_exactly_one_emoji") {
  CHECK(resolved("👍") == "👍");
  CHECK_FALSE(resolve("👍👍"));
  CHECK_FALSE(resolve("ok"));
  CHECK_FALSE(resolve("👍 ok"));
  CHECK_FALSE(resolve(""));
  CHECK(resolve("👨‍👩‍👧"));
}

TEST_CASE("reaction::skin_tones_resolve_and_reduce_to_their_base") {
  const Emoji toned = emoji("👍🏽");
  CHECK(base(toned) != toned);
  CHECK(base(toned).as_str() == "👍");
  CHECK(base(emoji("🔥")).as_str() == "🔥");
}

// The forms the data set also looks up: without the variation selector, without the keycap, with
// a variation selector appended.
TEST_CASE("reaction::resolve_normalises_unqualified_input") {
  CHECK(resolved("❤") == "❤️");
  CHECK(resolved("❤️") == "❤️");
  CHECK(resolved("#⃣") == "#️⃣");
  CHECK(resolved("#️") == "#️⃣");
  CHECK_FALSE(resolve("#"));
  CHECK(resolved("👍️") == "👍");
  CHECK_FALSE(resolve("ab"));
}

TEST_CASE("reaction::allowlist_unset_or_blank_allows_all") {
  CHECK(allows_all(std::nullopt));
  CHECK(allows_all("  "));
  CHECK(allows_all(" , ,"));
}

TEST_CASE("reaction::allowlist_refuses_an_unresolvable_entry_and_names_it") {
  CHECK(ReactionAllowlist::parse("👍, nope").error() ==
        R"(CHAT_REACTION_EMOJI: "nope" is not a single standard emoji)");
}

TEST_CASE("reaction::allowlist_matches_on_base") {
  const ReactionAllowlist a = allowlist("👍🏽, ❤, 👍");
  CHECK(std::ranges::equal(a.listing(), std::array<std::string_view, 2>{"👍", "❤️"}));
  CHECK(a.allows(emoji("👍🏿")));
  CHECK(a.allows(emoji("👍")));
  CHECK(a.allows(emoji("❤️")));
  CHECK_FALSE(a.allows(emoji("🔥")));
}

// Multi-person skin tones are emoji too, and the data set groups the mixed-tone handshake under 🤝.
TEST_CASE("reaction::mixed_tone_handshake_resolves") {
  CHECK(allowlist("🤝").allows(emoji("🫱🏻‍🫲🏿")));
}

TEST_CASE("reaction::validate_gives_the_form_that_is_stored") {
  CHECK(validate("❤", std::nullopt) == "❤️");
  CHECK(validate("❤️", std::nullopt) == "❤️");
  const std::optional narrowed = allowlist("👍🏽, ❤");
  CHECK(validate("👍🏻", narrowed) == "👍🏻");
  CHECK(validate("❤", narrowed) == "❤️");
}

TEST_CASE("reaction::validate_says_what_is_wrong") {
  const std::optional narrowed = allowlist("👍");
  for (const std::string_view raw : {"", "ab", "👍👍", "👍 ", " 👍"}) {
    INFO(raw);
    CHECK(validate(raw, std::nullopt).error() == ReactionError::NotAnEmoji);
    CHECK(validate(raw, narrowed).error() == ReactionError::NotAnEmoji);
  }
  CHECK(validate("🔥", narrowed).error() == ReactionError::NotAllowed);
  CHECK(to_string(ReactionError::NotAnEmoji) == "emoji must be exactly one standard emoji");
  CHECK(to_string(ReactionError::NotAllowed) == "emoji is not allowed on this deployment");
}
