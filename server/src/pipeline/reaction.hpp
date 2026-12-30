// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/reaction.rs`: the `chat_reaction` call. Once a turn is answered she may put
// an emoji on the user's message. The caller has rolled the dice; this is the payload, the call,
// the reading of the answer and the write.

#include "app_state.hpp"

#include "eros/core/persona.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace eros::server::pipeline::reaction {

// The body of a section that has nothing to say.
inline constexpr std::string_view NONE = "（无）";

// `payload`: the user message of the call. `others` is what the group's other members said this
// turn; that section, and the one of the `allowed` emoji, are there only when they have a body.
std::string payload(std::string_view persona_brief, std::string_view transcript,
                    std::string_view user_line, std::string_view reply, std::string_view others,
                    std::optional<std::span<const std::string_view>> allowed);

// `parse_emoji`: the `emoji` field of a model's answer; none when it holds no such object.
std::optional<std::string> parse_emoji(std::string_view answer);

// `react`'s arguments, under upstream's names.
struct Reacting {
  AppState state;
  llm::model_config::ResolvedReaction c;
  core::CompanionPersona persona;
  core::Uuid session_id;
  core::Uuid user_message_id;
  std::string user_line;
  std::string reply;
  bool romance_compatible = false;
  std::optional<std::string> client_id = {};
};

// Asks for her emoji on the user's message and writes it. The emoji stored; none when she puts
// none, the session is gone or the row has a reaction. A failure is logged. Runs on a strand.
boost::asio::awaitable<std::optional<std::string>> react(Reacting in);

// `react_in_group`'s arguments, under upstream's names.
struct ReactingInGroup {
  AppState state;
  llm::model_config::ResolvedReaction c;
  core::CompanionPersona persona;
  core::Uuid group_session_id;
  core::Uuid member_session_id;
  core::Uuid user_message_id;
  // The group's lines before the user's, as the caller words them.
  std::string transcript;
  std::string user_line;
  // Her messages of the turn; `NONE` when she did not speak.
  std::string reply;
  // The other members' lines.
  std::string others;
  std::optional<std::string> client_id = {};
};

// `react` for one member of a group. The generation is the group session's; none also when the
// member's own session is archived. Runs on a strand.
boost::asio::awaitable<std::optional<std::string>> react_in_group(ReactingInGroup in);

} // namespace eros::server::pipeline::reaction
