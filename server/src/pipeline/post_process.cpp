// SPDX-License-Identifier: MIT
#include "pipeline/post_process.hpp"

#include "app_state.hpp"
#include "log.hpp"
#include "pipeline/activity.hpp"
#include "pipeline/affinity_turn.hpp"
#include "pipeline/dreaming.hpp"
#include "pipeline/reaction.hpp"
#include "pipeline/turn.hpp"
#include "prompt/prompt.hpp"
#include "rng.hpp"
#include "task.hpp"

#include "eros/core/affinity_fwd.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/pde.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/text.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/error.hpp"
#include "eros/store/repo/memory.hpp"
#include "eros/store/repo/scan_state.hpp"
#include "eros/store/repo/session_archive.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace eros::server::pipeline {

namespace {

namespace asio = boost::asio;
namespace memory = store::repo::memory;
using log::kTarget;

bool blank(std::string_view text) { return core::trim(text).empty(); }

// `secretary_reply`: her reply as the turn's readers take it, the messages that are not blank, else
// the picture's caption.
std::string secretary_reply(std::span<const ProducedMessage> produced,
                            const std::optional<std::string>& image_caption) {
  std::string text;
  for (const ProducedMessage& message : produced) {
    if (blank(message.full_text)) {
      continue;
    }
    if (!text.empty()) {
      text += '\n';
    }
    text += message.full_text;
  }
  return text.empty() ? image_caption.value_or("") : text;
}

// The turn's passes that stage 5 ports: the user, character and pair insights, and the scene
// secretary. Each is off without its section, as upstream; one that is configured and due is
// logged as not run.
void warn_unported(const PostProcessInputs& in, std::string_view user_msg, bool user_turn,
                   bool on_date) {
  const llm::model_config::ModelConfig& config = *in.state.model_config;
  const auto warn = [&in](std::string_view task) {
    log::warn(kTarget, std::format("post-process: [tasks.{}] is not available yet session_id={}",
                                   task, in.session_id.to_string()));
  };
  const auto replied = [&](const auto& wanted) {
    return !user_msg.empty() &&
           std::ranges::any_of(in.produced, [&](const ProducedMessage& message) {
             return !message.full_text.empty() && wanted(message.full_text);
           });
  };
  const bool user_blank = blank(user_msg);
  if (replied([&](std::string_view) { return !user_blank; }) && config.resolve_insight_extract()) {
    warn("insight_extraction");
  }
  if (replied([](std::string_view text) { return !blank(text); }) &&
      config.resolve_character_insight_extract()) {
    warn("character_insight_extraction");
  }
  if (replied([&](std::string_view text) { return !user_blank && !blank(text); }) &&
      config.resolve_user_insight_extract()) {
    warn("user_insight_extraction");
  }
  if (in.secretary && user_turn && !on_date && !in.produced.empty() &&
      config.resolve_scene_secretary()) {
    warn(llm::model_config::SCENE_SECRETARY_TASK);
  }
}

// The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
// uninitialised to it. NOLINTBEGIN(clang-analyzer-core.CallAndMessage)
asio::awaitable<std::expected<void, std::string>>
embed_and_upsert(AppState state, memory::MemoryLayer layer, core::Uuid session_id,
                 core::Uuid user_id, std::optional<core::Uuid> instance_id, std::string content) {
  if (blank(content)) {
    co_return std::expected<void, std::string>{};
  }
  auto embedding = co_await state.embed->embed_document(content);
  if (!embedding) {
    co_return std::unexpected("embed failed: " + to_string(embedding.error()));
  }
  const auto written = co_await memory::upsert_if_live(
      state.pool, session_id, layer, session_id, user_id, instance_id, std::move(content),
      std::move(*embedding), std::nullopt, std::nullopt);
  if (!written) {
    co_return std::unexpected("memory insert failed: " + store::to_string(written.error()));
  }
  co_return std::expected<void, std::string>{};
}
// NOLINTEND(clang-analyzer-core.CallAndMessage)

// `write_turn`: the user's line on both layers. Her own words are left out, which recall would feed
// back to the model as hers to repeat.
asio::awaitable<void> write_turn(AppState state, core::Uuid session_id, core::Uuid user_id,
                                 core::Uuid instance_id, std::string user_msg) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto relationship =
      co_await embed_and_upsert(state, memory::MemoryLayer::Relationship, session_id, user_id,
                                instance_id, "用户：" + user_msg);
  if (!relationship) {
    log::warn(kTarget, "relationship memory upsert failed: " + relationship.error());
  }
  const auto profile = co_await embed_and_upsert(state, memory::MemoryLayer::Profile, session_id,
                                                 user_id, std::nullopt, user_msg);
  if (!profile) {
    log::warn(kTarget, "profile memory upsert failed: " + profile.error());
  }
}

asio::awaitable<void> nothing() { co_return; }

// `rand::random::<f64>()`.
double random_draw() {
  ThreadRng rng;
  return gen_f64(rng);
}

// Her reaction to the user's message, on a turn she answered and when the dice hit. A turn that
// cannot have one neither resolves the task nor rolls.
asio::awaitable<void> maybe_react(AppState state, core::CompanionPersona persona,
                                  core::Uuid session_id, core::Event::UserMessage message,
                                  std::string user_line, std::string reply) {
  if (blank(reply) || blank(user_line)) {
    co_return;
  }
  auto c = state.model_config->resolve_reaction();
  if (!c || !reaction_due(c->probability, random_draw())) {
    co_return;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await reaction::react({
      .state = state,
      .c = std::move(*c),
      .persona = std::move(persona),
      .session_id = session_id,
      .user_message_id = message.message_id,
      .user_line = std::move(user_line),
      .reply = std::move(reply),
      .romance_compatible = core::romance_compatible(message.affinity_scope),
      .client_id = message.audit ? message.audit->user : std::nullopt,
  });
}

} // namespace

bool reaction_due(double probability, double draw) { return draw < probability; }

std::span<const core::AffinityLine>
tier_drop_for(const core::Event& event, const core::ActionPlan& plan, const core::Worlds& setting) {
  if (plan.refusal_free || core::world_ruled_out(event, setting)) {
    return {};
  }
  const auto* message = std::get_if<core::Event::UserMessage>(&event.value);
  if (message == nullptr || !message->action ||
      plan.action_response != std::optional{core::ActionResponse::Refuse}) {
    return {};
  }
  return core::refusal_lines(*message->action);
}

asio::awaitable<void> run_with(PostProcessInputs inputs) {
  const AppState& state = inputs.state;
  const core::ActionPlan& plan = inputs.plan;
  // An archive or an erasure can land before the task starts. The writes check for themselves.
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto live = co_await store::repo::session_archive::is_live(state.pool, inputs.session_id);
  if (!live.value_or(false)) {
    co_return;
  }
  const auto turn = co_await activity::turn_session(state.pool, inputs.session_id);
  if (!turn) {
    log::warn(kTarget, std::format("post-process: turn session read failed: {} session_id={}",
                                   store::to_string(turn.error()), inputs.session_id.to_string()));
    co_return;
  }
  const bool on_date = turn->activity.has_value();
  const auto* message = std::get_if<core::Event::UserMessage>(&inputs.event.value);

  // Counted before anything else runs, so that a relationship's first turn places the scan's cursor
  // ahead of any later one.
  std::optional<store::repo::scan_state::Bumped> bumped;
  if (message != nullptr && !on_date) {
    bumped = co_await dreaming::bump_relationship(state.pool, inputs.instance_id,
                                                  message->message_id, std::nullopt);
  }

  const std::string user_msg = message != nullptr ? message->content : "";
  const bool action_turn = message != nullptr && message->action.has_value();
  const auto dropped =
      tier_drop_for(inputs.event, plan, prompt::persona_traits(inputs.persona).setting);
  // A date turn, and the accepted invitation that opens one, belong to the date's settlement.
  const bool activity_turn =
      on_date ||
      (action_turn && std::holds_alternative<core::UserAction::Date>(message->action->value) &&
       plan.action_response == std::optional{core::ActionResponse::Accept});

  std::string assistant_msg;
  for (const ProducedMessage& produced : inputs.produced) {
    if (&produced != &inputs.produced.front()) {
      assistant_msg += '\n';
    }
    assistant_msg += produced.full_text;
  }
  const bool remembered = !on_date && !user_msg.empty() &&
                          std::ranges::any_of(inputs.produced, [](const ProducedMessage& m) {
                            return !m.full_text.empty();
                          });

  warn_unported(inputs, user_msg, message != nullptr, on_date);
  asio::awaitable<void> memories = remembered ? write_turn(state, inputs.session_id, inputs.user_id,
                                                           inputs.instance_id, user_msg)
                                              : nothing();
  asio::awaitable<void> affinity = run_affinity_turn(AffinityTurn{
      .state = state,
      .session_id = turn->relationship,
      .user_id = inputs.user_id,
      .instance_id = inputs.instance_id,
      .persona = inputs.persona,
      .action = plan.action_type,
      .user_msg = user_msg,
      .eval_text = affinity_eval_text(plan.action_type, assistant_msg, plan.image_caption),
      .rule_deltas = plan.affinity_deltas,
      .affinity_scope = message != nullptr ? message->affinity_scope : core::AffinityScope::bond(),
      .user_message_id = message != nullptr ? std::optional{message->message_id} : std::nullopt,
      .client_id = message != nullptr && message->audit ? message->audit->user : std::nullopt,
      .action_turn = action_turn,
      .tier_drop = {dropped.begin(), dropped.end()},
      .journal_tz = std::nullopt,
      .activity_turn = activity_turn,
  });
  asio::awaitable<void> reaction =
      inputs.reaction && message != nullptr
          ? maybe_react(state, inputs.persona, inputs.session_id, *message,
                        turn::with_image(inputs.reaction->user_image ? &*inputs.reaction->user_image
                                                                     : nullptr,
                                         user_msg),
                        secretary_reply(inputs.produced, plan.image_caption))
          : nothing();
  co_await join(join(std::move(memories), std::move(affinity)), std::move(reaction));

  if (bumped) {
    dreaming::scan_if_due(state, inputs.instance_id, *bumped);
  }
}

void spawn_post_process(const asio::any_io_executor& executor, PostProcessInputs inputs) {
  spawn(executor, run_with(std::move(inputs)));
}

} // namespace eros::server::pipeline
