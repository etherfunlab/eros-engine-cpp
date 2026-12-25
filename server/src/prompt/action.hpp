// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `prompt.rs`, the texts of a user action: its phrase, the lines the judge, the reply,
// the history and the image composer read, and what her answer to it is called.

#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/types_fwd.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::prompt {

// What `accept` and `refuse` mean on an action, in that order.
using Outcomes = std::pair<std::string_view, std::string_view>;

// How much a tip feels like to the persona, in powers of ten: the subjective reading of the amount.
std::string_view tip_tier_adjective(double amount_usd);

// What a tip is worth, as one thing it would buy: the objective reading of the amount.
std::string_view tip_value_noun(double amount_usd);

// The event phrase for a user action, from the persona's side and without a subject: 「递给你 2
// 杯「威士忌」」「凑过来想亲你」. A name the user supplies is quoted with 「」 so it reads as data;
// the words of `custom` and `custom_together` are not, since they feed the user-role history
// marker only.
std::string action_phrase(const core::UserAction& a);

// The action as `[user_action]` states it: 「对方凑过来想亲你」, the user's own words quoted, with
// the reply's suffix of `undress`. A tip adds how much it feels like to the persona, never the
// amount.
std::string action_subject(const core::UserAction& a, std::optional<core::Undress> undress);

// The action as the judge's `[用户动作]` line states it: `action_subject` with the judge's suffix.
std::string asked_action(const core::UserAction& a, std::optional<core::Undress> undress);

// The history marker that precedes the user's own text: 「（想抱你）」, with the suffix of
// `undress` inside it. It carries no outcome.
std::string action_marker(const core::UserAction& a, std::optional<core::Undress> undress);

// A stored user row's text with its action marker in front, as the reply's history reads it: the
// action on the row's `metadata.action`, worded with the `fkk` stored beside it.
std::string stored_user_text(const core::Value* meta, std::string_view text,
                             bool romance_compatible);

// `stored_user_text` as a transcript reads it: a half undress adds nothing to the marker.
std::string transcript_user_text(const core::Value* meta, std::string_view text,
                                 bool romance_compatible);

// A user turn's text with its action marker in front, worded with `undress`; the text unchanged
// when `action` is null.
std::string user_text_with_action(const core::UserAction* action,
                                  std::optional<core::Undress> undress, std::string_view text);

// The per-turn `[user_action]` fragment appended to an action turn's system prompt: the action and
// the judge's conclusion about it. A tip closes on the persona's `tip_personality` when it has one.
std::string user_action_context(const core::UserAction& a, std::optional<core::Undress> undress,
                                core::ActionResponse response,
                                std::optional<std::string_view> tip_personality);

// The answers of a social action: whether she fell for it, took it up or agreed to it; nullopt on
// every other action, whose answers are 你接受了 / 你没有接受.
std::optional<Outcomes> social_outcomes(const core::UserAction& a);

// The action and the decided response as one sentence: 「对方凑过来想亲你，你没有接受。」
std::string action_outcome(const core::UserAction& a, std::optional<core::Undress> undress,
                           core::ActionResponse response);

// The user line the image composer reads: the marker-prefixed text, then the outcome sentence on
// an action turn, both worded with `undress` when it leaves the pair naked. No action leaves the
// text unchanged.
std::string composer_user_text(const core::UserAction* action, std::optional<core::Undress> undress,
                               std::optional<core::ActionResponse> response, std::string_view text);

} // namespace eros::server::prompt
