// SPDX-License-Identifier: MIT
#include "pipeline/post_process.hpp"

#include "app_state.hpp"
#include "log.hpp"
#include "pipeline/activity.hpp"
#include "pipeline/affinity_turn.hpp"
#include "pipeline/dreaming.hpp"
#include "pipeline/insights.hpp"
#include "pipeline/reaction.hpp"
#include "pipeline/scene.hpp"
#include "pipeline/turn.hpp"
#include "prompt/action.hpp"
#include "prompt/holiday.hpp"
#include "prompt/prompt.hpp"
#include "rng.hpp"
#include "task.hpp"

#include "eros/core/affinity_fwd.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/pde.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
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

#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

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

// Where the scene secretary puts her now that the turn is over, which is her place from here on.
// Nothing on a date, and nothing without a message of hers.
asio::awaitable<void> note_scene(AppState state, core::CompanionPersona persona,
                                 core::Uuid session_id, core::Uuid user_message_id,
                                 SecretaryTurn turn, std::string user_msg, std::string reply,
                                 holiday::UserLocale locale) {
  auto config = state.model_config->resolve_scene_secretary();
  if (!config) {
    co_return;
  }
  std::string user = turn::with_image(turn.user_image ? &*turn.user_image : nullptr, user_msg);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await scene::note(
      std::move(state), std::move(*config), std::move(persona), session_id, user_message_id,
      std::move(turn.stored_place), std::move(turn.scene), std::move(user), std::move(reply),
      prompt::NowContext::for_user(locale, core::utc_now()), turn.romance_compatible);
}

asio::awaitable<void> human_insights(AppState state, std::vector<InsightTurn> messages,
                                     core::Uuid user_id) {
  for (const InsightTurn& message : messages) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await extract_insights(state, message, user_id);
  }
}

asio::awaitable<void> character_insights(AppState state, std::vector<InsightTurn> messages,
                                         core::Uuid instance_id) {
  for (const InsightTurn& message : messages) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await extract_character_insights(state, message, message.session_id, instance_id);
  }
}

asio::awaitable<void> user_insights(AppState state, std::vector<InsightTurn> messages,
                                    core::Uuid instance_id) {
  for (const InsightTurn& message : messages) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await extract_user_insights(state, message, message.session_id, instance_id);
  }
}

// The three chains side by side, each over the turn's messages one after another.
asio::awaitable<void> insight_chains(AppState state, std::vector<InsightTurn> messages,
                                     core::Uuid user_id, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await join(join(human_insights(state, messages, user_id),
                     character_insights(state, messages, instance_id)),
                user_insights(state, messages, instance_id));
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
                                                  message->message_id, inputs.user_locale.timezone);
  }

  // The action's marker stands in front of the text for every pass below, so that a turn that is
  // an action alone is not empty to them. How undressed the two were is left out.
  const std::string user_msg =
      message != nullptr
          ? prompt::user_text_with_action(message->action ? &*message->action : nullptr,
                                          std::nullopt, message->content)
          : "";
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
  const std::optional<std::string> client_id =
      message != nullptr && message->audit ? message->audit->user : std::nullopt;
  std::vector<InsightTurn> read;
  for (const ProducedMessage& produced : inputs.produced) {
    if (!user_msg.empty() && !produced.full_text.empty()) {
      read.push_back({
          .session_id = inputs.session_id,
          .message_id = produced.message_id,
          .user_msg = user_msg,
          .assistant_msg = produced.full_text,
          .audit_user = client_id,
      });
    }
  }
  const bool remembered = !on_date && !read.empty();

  asio::awaitable<void> memories = remembered ? write_turn(state, inputs.session_id, inputs.user_id,
                                                           inputs.instance_id, user_msg)
                                              : nothing();
  asio::awaitable<void> insights =
      insight_chains(state, std::move(read), inputs.user_id, inputs.instance_id);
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
      .client_id = client_id,
      .action_turn = action_turn,
      .tier_drop = {dropped.begin(), dropped.end()},
      .journal_tz = inputs.user_locale.timezone,
      .activity_turn = activity_turn,
  });
  const std::string reply = secretary_reply(inputs.produced, plan.image_caption);
  asio::awaitable<void> reaction =
      inputs.reaction && message != nullptr
          ? maybe_react(state, inputs.persona, inputs.session_id, *message,
                        turn::with_image(inputs.reaction->user_image ? &*inputs.reaction->user_image
                                                                     : nullptr,
                                         user_msg),
                        reply)
          : nothing();
  asio::awaitable<void> place =
      inputs.secretary && message != nullptr && !on_date && !inputs.produced.empty()
          ? note_scene(state, inputs.persona, inputs.session_id, message->message_id,
                       *inputs.secretary, user_msg, reply, inputs.user_locale)
          : nothing();
  co_await join(join(join(std::move(memories), std::move(affinity)), std::move(insights)),
                join(std::move(place), std::move(reaction)));

  if (bumped) {
    std::vector<core::Uuid> produced;
    produced.reserve(inputs.produced.size());
    for (const ProducedMessage& one : inputs.produced) {
      produced.push_back(one.message_id);
    }
    co_await dreaming::scan_if_due(state, inputs.instance_id, *bumped, message->message_id,
                                   std::move(produced));
  }
}

void spawn_post_process(const asio::any_io_executor& executor, PostProcessInputs inputs) {
  spawn(executor, run_with(std::move(inputs)));
}

} // namespace eros::server::pipeline
