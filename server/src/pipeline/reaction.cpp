// SPDX-License-Identifier: MIT
#include "pipeline/reaction.hpp"

// A bare "reaction.hpp" is this directory's.
#include "../reaction.hpp"
#include "app_state.hpp"
#include "cancelled.hpp"
#include "dto.hpp"
#include "log.hpp"
#include "pipeline/judge.hpp"
#include "pipeline/output_filter.hpp"
#include "pipeline/signals.hpp"
#include "pipeline/transcript.hpp"
#include "timeout.hpp"

#include "eros/core/json_read.hpp"
#include "eros/core/text.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/error.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/group.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <array>
#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline::reaction {

namespace asio = boost::asio;

namespace {

using llm::model_config::REACTION_TASK;
using llm::model_config::ResolvedReaction;
using llm::openrouter::ChatRequest;
using llm::openrouter::ChatResponse;
using log::kTarget;

// `Answer`, which is its one field.
std::string read_answer(core::json::JsonReader& reader) {
  constexpr auto FIELDS = std::to_array<std::string_view>({"emoji"});
  constexpr std::array<bool, FIELDS.size()> DEFAULTS{false};
  std::optional<std::string> emoji;
  dto::read_struct(reader, "struct Answer", FIELDS, DEFAULTS, false,
                   [&](std::size_t) { emoji = reader.read_string(); });
  if (!emoji) {
    reader.missing_field("emoji");
  }
  return std::move(*emoji);
}

std::optional<std::span<const std::string_view>> allowed_of(const AppState& state) {
  const auto& allowlist = state.config->reaction_emoji;
  return allowlist ? std::optional(allowlist->listing()) : std::nullopt;
}

ChatRequest request_for(const ResolvedReaction& c, const std::string& model,
                        const std::string& user_payload, core::Uuid session_id,
                        const std::optional<std::string>& client_id) {
  ChatRequest req;
  req.model = model;
  req.messages = {
      {.role = "system", .content = c.prompt},
      {.role = "user", .content = user_payload},
  };
  req.temperature = static_cast<float>(c.temperature);
  req.max_tokens = c.max_tokens;
  req.sampling = c.sampling;
  req.user = client_id;
  req.session_id = session_id.to_string();
  req.task = std::string(REACTION_TASK);
  return req;
}

// `ask`: the emoji she puts, within the deployment's range. Only a failed call or one out of time
// moves on to the next model; whatever a model answers settles it.
asio::awaitable<std::optional<std::string>> ask(AppState state, ResolvedReaction c,
                                                std::string user_payload, core::Uuid session_id,
                                                std::optional<std::string> client_id) {
  std::vector<std::string> chain{c.model};
  chain.insert(chain.end(), c.fallback_model.begin(), c.fallback_model.end());
  for (const std::string& model : chain) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto called = co_await timeout<std::expected<ChatResponse, llm::LlmError>>(
        FILTER_TIMEOUT,
        state.openrouter->execute(request_for(c, model, user_payload, session_id, client_id)));
    if (!called) {
      log::warn(kTarget, std::format("reaction: timeout; next model={}", model));
      continue;
    }
    if (!*called) {
      log::warn(kTarget, std::format("reaction: model error; next model={} error={}", model,
                                     to_string(called->error())));
      continue;
    }
    const ChatResponse& response = **called;
    co_await record_generation(state.pool, GenerationRecord{
                                               .task = std::string(REACTION_TASK),
                                               .session_id = session_id,
                                               .generation_id = response.generation_id,
                                               .model = response.model,
                                               .served_model = response.model,
                                               .usage = response.usage,
                                           });
    const std::optional<std::string> emoji = parse_emoji(response.reply);
    if (!emoji) {
      co_return std::nullopt;
    }
    const auto valid = server::reaction::validate(core::trim(*emoji), state.config->reaction_emoji);
    if (!valid) {
      co_return std::nullopt;
    }
    co_return std::string(*valid);
  }
  co_return std::nullopt;
}

} // namespace

std::string payload(std::string_view persona_brief, std::string_view transcript,
                    std::string_view user_line, std::string_view reply, std::string_view others,
                    std::optional<std::span<const std::string_view>> allowed) {
  std::string out(core::trim(persona_brief));
  const auto section = [&out](std::string_view heading, std::string_view body) {
    if (!out.empty()) {
      out += "\n\n";
    }
    out.append(heading).append("\n").append(body);
  };
  section("[最近对话]", core::trim(transcript).empty() ? NONE : transcript);
  section("[对方这条消息]", user_line);
  section("[她的回复]", reply);
  if (!core::trim(others).empty()) {
    section("[群友的回复]", others);
  }
  if (allowed) {
    std::string listed;
    for (const std::string_view emoji : *allowed) {
      if (!listed.empty()) {
        listed += ' ';
      }
      listed += emoji;
    }
    section("[可用表情]", listed);
  }
  return out;
}

std::optional<std::string> parse_emoji(std::string_view answer) {
  return parse_llm_json(answer, read_answer);
}

asio::awaitable<std::optional<std::string>> react(Reacting in) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const std::string transcript = co_await transcript_before(
      in.state.pool, in.session_id, in.user_message_id, in.romance_compatible);
  std::string user_payload = payload(build_persona_brief(in.persona), transcript, in.user_line,
                                     in.reply, "", allowed_of(in.state));
  std::optional<std::string> emoji = co_await ask(
      in.state, std::move(in.c), std::move(user_payload), in.session_id, std::move(in.client_id));
  if (!emoji) {
    co_return std::nullopt;
  }
  const auto written = co_await store::repo::chat::set_character_reaction_if_live(
      in.state.pool, in.session_id, in.user_message_id, *emoji);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!written) {
    log::warn(kTarget, std::format("reaction: write failed session_id={} error={}",
                                   in.session_id.to_string(), store::to_string(written.error())));
  }
  if (!written.value_or(false)) {
    co_return std::nullopt;
  }
  co_return std::move(emoji);
}

asio::awaitable<std::optional<std::string>> react_in_group(ReactingInGroup in) {
  std::string user_payload = payload(build_persona_brief(in.persona), in.transcript, in.user_line,
                                     in.reply, in.others, allowed_of(in.state));
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  std::optional<std::string> emoji =
      co_await ask(in.state, std::move(in.c), std::move(user_payload), in.group_session_id,
                   std::move(in.client_id));
  if (!emoji) {
    co_return std::nullopt;
  }
  const auto written = co_await store::repo::group::add_reaction_if_live(
      in.state.pool, in.group_session_id, in.user_message_id, in.member_session_id, *emoji);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!written) {
    log::warn(kTarget,
              std::format("reaction: group write failed group_session_id={} member_session_id={} "
                          "error={}",
                          in.group_session_id.to_string(), in.member_session_id.to_string(),
                          store::to_string(written.error())));
  }
  if (!written.value_or(false)) {
    co_return std::nullopt;
  }
  co_return std::move(emoji);
}

} // namespace eros::server::pipeline::reaction
