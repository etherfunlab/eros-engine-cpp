// SPDX-License-Identifier: MIT
#include "pipeline/reply_request.hpp"

#include "app_state.hpp"
#include "cancelled.hpp"
#include "error.hpp"
#include "log.hpp"
#include "pipeline/activity.hpp"
#include "pipeline/handlers.hpp"
#include "pipeline/scene.hpp"
#include "pipeline/turn.hpp"
#include "prompt/action.hpp"
#include "prompt/anniversary.hpp"
#include "prompt/history_window.hpp"
#include "prompt/memory_hygiene.hpp"
#include "prompt/prompt.hpp"
#include "prompt/relationship_context.hpp"
#include "prompt/repetition.hpp"
#include "prompt/tone.hpp"

#include "eros/core/debug_str.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tone.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/activity.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/character_insight.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/story.hpp"
#include "eros/store/repo/world.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::pipeline {

namespace {

namespace asio = boost::asio;
namespace character_insight = store::repo::character_insight;
namespace chat = store::repo::chat;
using log::kTarget;

// Script fragments and story episodes recalled per turn.
constexpr std::int32_t WORLD_RECALL_K = 3;
constexpr std::int32_t STORY_RECALL_K = 3;

template <class T> const T* pointer(const std::optional<T>& value) {
  return value ? &*value : nullptr;
}

// The user message of `event`. Any other event reads as one that carries nothing, which is what
// upstream's `_` arms give it.
core::Event::UserMessage sent_message(const core::Event& event) {
  const auto* const sent = std::get_if<core::Event::UserMessage>(&event.value);
  return sent == nullptr ? core::Event::UserMessage{} : *sent;
}

// Rust's `{:?}` of a `MemoryScope`.
std::string_view debug_name(core::MemoryScope scope) {
  switch (scope) {
  case core::MemoryScope::Full:
    return "Full";
  case core::MemoryScope::NeutralAndRelationship:
    return "NeutralAndRelationship";
  case core::MemoryScope::RelationshipOnly:
    return "RelationshipOnly";
  case core::MemoryScope::NeutralOnly:
    return "NeutralOnly";
  case core::MemoryScope::InsightsOnly:
    return "InsightsOnly";
  case core::MemoryScope::None:
    return "None";
  }
  return "";
}

// Rust's `{:?}` of a list of strings.
std::string debug_list(std::span<const std::string> items) {
  std::string out = "[";
  for (const std::string& item : items) {
    if (out.size() > 1) {
      out += ", ";
    }
    out += core::json::debug_str(item);
  }
  return out + "]";
}

void log_scopes(core::MemoryScope memory, core::AffinityScope affinity, core::RecallGate gate,
                bool x_on, bool y_on) {
  const bool defaults =
      memory == core::MemoryScope_default() && affinity == core::AffinityScope::bond();
  if (defaults) {
    log::debug(kTarget, std::format("chat scopes resolved (defaults) memory_scope={} "
                                    "affinity_axes_active={} bond_tier={} chem_tier={}",
                                    debug_name(memory), affinity.active_count(), gate.bond_tier,
                                    gate.chem_tier));
  } else {
    log::info(kTarget, std::format("chat scopes resolved (non-default) memory_scope={} "
                                   "affinity_axes_active={} x_on={} y_on={} bond_tier={} "
                                   "chem_tier={}",
                                   debug_name(memory), affinity.active_count(), x_on, y_on,
                                   gate.bond_tier, gate.chem_tier));
  }
}

// The newest `HISTORY_WINDOW` rows up to the driving one, which is the last; the newest of the
// session when the driving row is not in it. The slots a date's own rows leave are filled with the
// parent's, up to and including her accepting reply.
asio::awaitable<std::expected<std::vector<chat::ChatMessage>, store::Error>>
history_for(store::Pool pool, core::Uuid session_id, core::Uuid user_message_id,
            std::optional<store::repo::activity::ActivityRecord> date) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto rows =
      co_await chat::history_up_to(pool, session_id, user_message_id, handlers::HISTORY_WINDOW);
  if (rows && rows->empty()) {
    rows = co_await chat::history(pool, session_id, handlers::HISTORY_WINDOW, 0);
  }
  if (!rows || !date) {
    co_return std::move(rows);
  }
  const std::int64_t room = handlers::HISTORY_WINDOW - std::ssize(*rows);
  if (room <= 0) {
    co_return std::move(rows);
  }
  auto earlier = co_await chat::history_through(pool, date->session_id,
                                                date->started_at.value_or(date->created_at), room);
  if (earlier) {
    std::ranges::move(*rows, std::back_inserter(*earlier));
  }
  co_return std::move(earlier);
}

// The persona's World memories: her digest, and the script fragments nearest to the turn's query
// when there is an embedding of it. None while the world or its prompt is off, for an owner not
// enrolled, and for a persona without a digest.
asio::awaitable<std::optional<prompt::WorldContext>>
fetch_world_context(AppState state, core::Uuid user_id, core::Uuid instance_id,
                    std::optional<std::vector<float>> query_embedding) {
  if (state.config->world.disabled || state.config->world.prompt_disabled ||
      !state.world_configured) {
    co_return std::nullopt;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto digest = co_await store::repo::world::fetch_digest(state.pool, user_id, instance_id);
  if (!digest) {
    log::warn(kTarget, std::format("world digest fetch failed: {}", to_string(digest.error())));
    co_return std::nullopt;
  }
  if (!*digest) {
    co_return std::nullopt;
  }
  prompt::WorldContext out{.digest = std::move(**digest), .fragments = {}};
  if (query_embedding) {
    auto found = co_await store::repo::world::search_fragments(
        state.pool, user_id, instance_id, std::move(*query_embedding), WORLD_RECALL_K);
    if (found) {
      out.fragments = std::move(*found);
    } else {
      log::warn(kTarget, std::format("world fragment search failed: {}", to_string(found.error())));
    }
  }
  co_return out;
}

// The persona's stories, as `fetch_world_context` reads her World memories. They stand on those:
// a world that is not configured has none.
asio::awaitable<std::optional<prompt::StoriesContext>>
fetch_stories_context(AppState state, core::Uuid user_id, core::Uuid instance_id,
                      std::optional<std::vector<float>> query_embedding) {
  const auto& world = state.config->world;
  if (world.disabled || world.stories_disabled || world.stories_prompt_disabled ||
      !state.world_configured || !state.stories_configured) {
    co_return std::nullopt;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto digest = co_await store::repo::story::fetch_story_digest(state.pool, user_id, instance_id);
  if (!digest) {
    log::warn(kTarget, std::format("story digest fetch failed: {}", to_string(digest.error())));
    co_return std::nullopt;
  }
  if (!*digest) {
    co_return std::nullopt;
  }
  prompt::StoriesContext out{.digest = std::move(**digest), .episodes = {}};
  if (query_embedding) {
    auto found = co_await store::repo::story::search_story_memories(
        state.pool, user_id, instance_id, std::move(*query_embedding), STORY_RECALL_K);
    if (found) {
      out.episodes = std::move(*found);
    } else {
      log::warn(kTarget, std::format("story memory search failed: {}", to_string(found.error())));
    }
  }
  co_return out;
}

asio::awaitable<std::optional<character_insight::CharacterInsightsRow>>
load_character_insights(store::Pool pool, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto loaded = co_await character_insight::load(pool, instance_id);
  if (!loaded) {
    log::warn(kTarget, std::format("character_insights load failed; [character_state] omitted "
                                   "error={} instance_id={}",
                                   to_string(loaded.error()), instance_id.to_string()));
    co_return std::nullopt;
  }
  co_return std::move(*loaded);
}

// What `[character_state]` shows of `row`: nothing while noise cancellation is off, and not her
// place while the scene director, whose it is, is on.
std::optional<character_insight::CharacterInsightsRow>
shown_insights(const AppState& state, std::optional<character_insight::CharacterInsightsRow> row) {
  if (!row || state.config->chat_noise_cancellation_disabled) {
    return std::nullopt;
  }
  return state.model_config->scene_director_enabled() ? scene::placeless(std::move(*row)) : row;
}

// The caller's traits the resolved tier lets into the prompt; the rest are logged.
std::vector<core::PromptTrait> kept_traits(const core::Event::UserMessage& message,
                                           const llm::model_config::ResolvedModel& resolved) {
  auto [kept, dropped] = handlers::filter_traits(message.prompt_traits, resolved.allow_traits);
  if (!dropped.empty()) {
    log::info(kTarget, std::format("prompt_traits: dropped tags not allowed for tier tier={} "
                                   "kept={} dropped_tags={}",
                                   core::json::debug_str(message.tier.value_or("<none>")),
                                   kept.size(), debug_list(dropped)));
  }
  return std::move(kept);
}

std::vector<std::string> tags_of(const std::vector<core::PromptTrait>& traits) {
  std::vector<std::string> out;
  out.reserve(traits.size());
  for (const core::PromptTrait& trait : traits) {
    out.push_back(trait.tag);
  }
  return out;
}

// `[user_action]` of a turn that carries a decided action, else nothing.
std::string user_action_block(const core::DecisionInput& input,
                              const core::Event::UserMessage& message, const core::ActionPlan& plan,
                              bool compatible) {
  if (!message.action || !plan.action_response) {
    return "";
  }
  return prompt::user_action_context(*message.action,
                                     core::fkk_undress(*message.action, message.fkk, compatible),
                                     *plan.action_response, input.persona.genome.tip_personality);
}

// The reactions set since the user's previous message, theirs and hers, as the prompt's block.
asio::awaitable<std::string> reactions_block(store::Pool pool, core::Uuid session_id,
                                             core::Uuid user_message_id, bool strip) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto reacted =
      co_await chat::reactions_since_previous_user_row(pool, session_id, user_message_id);
  if (!reacted) {
    log::warn(kTarget, std::format("reactions read failed; [reactions] omitted error={} "
                                   "session_id={}",
                                   to_string(reacted.error()), session_id.to_string()));
    co_return std::string{};
  }
  // Her own line is quoted as history shows it; the user's as read.
  std::vector<std::string> sources;
  sources.reserve(reacted->size());
  for (const chat::ReactedMessage& row : *reacted) {
    sources.push_back(row.role == "user" ? row.content
                                         : handlers::reaction_quote_source(row.content, strip));
  }
  std::vector<prompt::ReactionLine> lines;
  lines.reserve(reacted->size());
  for (std::size_t i = 0; i < reacted->size(); ++i) {
    const chat::ReactedMessage& row = (*reacted)[i];
    const bool by_her = row.role == "user";
    lines.push_back({
        .content = sources[i],
        .is_image = by_her ? row.has_image_url : row.is_image,
        .is_action = row.is_action,
        .emoji = row.reaction,
        .by_her = by_her,
    });
  }
  co_return prompt::reactions_context(lines);
}

// The rows of `history` the turn injects: as the model reads them, cut by the character-insight
// window ladder unless noise cancellation is off, then without echoes.
std::vector<repetition::Injected>
injected_history(const std::vector<chat::ChatMessage>& history,
                 const character_insight::CharacterInsightsRow* insights, const config::Env& config,
                 const core::Uuid& session_id, const core::Uuid& user_message_id, bool compatible) {
  const auto cancel = [&](std::vector<repetition::Injected> rows) {
    return handlers::apply_echo_cancellation(std::move(rows), user_message_id,
                                             config.chat_echo_cancellation_disabled, session_id);
  };
  if (config.chat_noise_cancellation_disabled) {
    return cancel(handlers::model_facing_history(history, false, compatible));
  }
  const std::size_t filled = history_window::filled_field_count(insights);
  const std::size_t extra = history_window::window_extra(filled);
  const auto assistant_before = std::ranges::count_if(
      history, [](const auto& m) { return !m.channel && m.role == "assistant"; });
  auto faced = handlers::model_facing_history(history, true, compatible);
  const auto stripped_empty =
      assistant_before - std::ranges::count(faced, "assistant", &repetition::Injected::role);
  const std::size_t before = faced.size();
  auto selected = history_window::select_window(std::move(faced), user_message_id, extra);
  if (stripped_empty > 0 || selected.size() < before) {
    log::info(kTarget, std::format("injected history shortened by the leading-sentence strip "
                                   "and/or the character_insights window ladder "
                                   "insight_fields={} extra={} stripped_empty={} before={} "
                                   "after={} session_id={}",
                                   filled, extra, stripped_empty, before, selected.size(),
                                   session_id.to_string()));
  }
  return cancel(std::move(selected));
}

} // namespace

llm::openrouter::ChatRequest assemble_chat_request(llm::model_config::ResolvedModel resolved,
                                                   std::string system_prompt,
                                                   std::vector<repetition::Injected> injected,
                                                   const core::LlmAudit* audit) {
  llm::openrouter::ChatRequest request;
  request.model = std::move(resolved.model);
  request.fallback_model = std::move(resolved.fallback_model);
  request.messages.reserve(injected.size() + 1);
  request.messages.push_back({.role = "system", .content = std::move(system_prompt)});
  for (repetition::Injected& row : injected) {
    request.messages.push_back({.role = std::move(row.role), .content = std::move(row.text)});
  }
  request.temperature = static_cast<float>(resolved.temperature);
  request.sampling = resolved.sampling;
  request.max_tokens = resolved.max_tokens;
  if (audit != nullptr) {
    request.user = audit->user;
    request.session_id = audit->session_id;
    request.metadata = audit->metadata;
  }
  request.task = handlers::CHAT_TASK;
  return request;
}

asio::awaitable<std::expected<ReplyRequest, AppError>>
build_reply_request_with(AppState state, core::DecisionInput input, core::ActionPlan plan,
                         core::Uuid session_id, core::Uuid user_id, core::Uuid instance_id,
                         core::Uuid user_message_id, prompt::NowContext now, bool render_reactions,
                         turn::TurnFacts facts, bool carry_outfit, core::Tone tone) {
  const bool focused = core::on_focused_template(tone);
  const core::Event::UserMessage message = sent_message(input.event);

  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto session = co_await activity::turn_session(state.pool, session_id);
  if (!session) {
    co_return std::unexpected(AppError::sqlx(session.error()));
  }
  auto history = co_await history_for(state.pool, session_id, user_message_id, session->activity);
  if (!history) {
    co_return std::unexpected(AppError::sqlx(history.error()));
  }

  std::string query_text = message.content;
  for (const chat::ChatMessage& row : *history) {
    if (row.id == user_message_id && row.role == "user") {
      query_text = handlers::recall_query_text(row);
    }
  }

  const auto [insight_mode, profile_on, relationship_on] = resolve(message.memory_scope);
  // The scope is the ceiling; this turn's affinity narrows within it.
  const core::RecallGate gate = core::RecallGate::from_affinity(input.affinity);
  log_scopes(message.memory_scope, message.affinity_scope, gate, profile_on, relationship_on);

  auto recall = co_await handlers::recall_memory(state, user_id, instance_id, std::move(query_text),
                                                 profile_on && gate.recalls_profile_layer(),
                                                 relationship_on, handlers::TEXT_RECALL_TIER);
  const std::optional<std::vector<float>> query_embedding = std::move(recall.second);
  auto [profile_groups, relationship_facts] = std::move(recall.first).render(gate);

  auto bullets = co_await handlers::load_human_insight_bullets(state.pool, user_id, insight_mode);
  const std::size_t withheld = std::erase_if(bullets, [&gate](const std::string& bullet) {
    return !handlers::insight_bullet_allowed(bullet, gate);
  });
  if (withheld > 0) {
    log::debug(kTarget, std::format("insight bullets gated withheld={} bond_tier={} chem_tier={}",
                                    withheld, gate.bond_tier, gate.chem_tier));
  }
  if (!bullets.empty()) {
    profile_groups.emplace(profile_groups.begin(), "基础画像", std::move(bullets));
  }

  llm::model_config::ResolvedModel resolved =
      state.model_config->resolve(handlers::CHAT_TASK, message.tier);
  const std::vector<core::PromptTrait> traits = kept_traits(message, resolved);

  std::vector<std::string> emotional_context;
  if (!focused) {
    auto reasons = co_await store::repo::affinity::recent_emotional_reasons(
        state.pool, session->relationship, user_message_id, 1);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    if (reasons) {
      emotional_context = std::move(*reasons);
    } else {
      log::warn(kTarget,
                std::format("recent_emotional_reasons fetch failed; [emotional_context] omitted "
                            "error={} session_id={}",
                            to_string(reasons.error()), session->relationship.to_string()));
    }
  }

  std::tie(profile_groups, relationship_facts) =
      memory_hygiene::prune_recalled(std::move(profile_groups), std::move(relationship_facts));

  const auto world = co_await fetch_world_context(state, user_id, instance_id, query_embedding);
  const auto stories = co_await fetch_stories_context(state, user_id, instance_id, query_embedding);
  const auto insights = co_await load_character_insights(state.pool, instance_id);

  const auto relationship_ctx = co_await handlers::load_relationship_context(
      state, instance_id, query_embedding, relationship_on);
  const auto shared_memories = relationship_context::render_shared_memories(
      pointer(relationship_ctx), relationship_facts,
      now.user_timezone.value_or(core::tz::Zone::from_name("UTC").value()),
      relationship_context::SHARED_MEMORIES_BUDGET_CHARS);
  std::optional<core::NaiveDate> today;
  if (now.user_timezone) {
    today = now.user_timezone->local_date(now.now);
  }
  std::vector<std::string> anniversaries;
  if (relationship_ctx) {
    anniversaries = anniversary::anniversary_lines(relationship_ctx->recurring, today);
  }

  std::optional<std::string> carried;
  if (carry_outfit) {
    carried = facts.carried_outfit(state.model_config->wardrobe_enabled());
  }
  const std::optional<std::string> outfit = facts.reply_outfit(plan, std::move(carried));
  const auto character_state = shown_insights(state, insights);

  const prompt::PromptInputs shown{
      .persona = input.persona,
      .profile_groups = profile_groups,
      .relationship_facts = relationship_facts,
      .affinity = &input.affinity,
      .hints = plan.context_hints,
      .reply_mode = plan.reply_mode,
      .clothing = outfit,
      .prompt_traits = traits,
      .affinity_scope = message.affinity_scope,
      .emotional_context = emotional_context,
      .world = pointer(world),
      .stories = pointer(stories),
      .quote = pointer(message.quote),
      .character_state = pointer(character_state),
      .nudges = plan.nudges,
      .now = now,
      .body_state = facts.body_state,
      .needs = facts.needs,
      .event = &facts.event_lines,
      .shared_memories = shared_memories,
      .anniversaries = anniversaries,
  };
  std::string system_prompt;
  if (tone == core::Tone::Mean) {
    system_prompt = prompt::build_mean_prompt(shown);
  } else if (focused) {
    system_prompt = prompt::build_focused_prompt(shown);
  } else {
    system_prompt = prompt::build_prompt(shown);
  }
  if (render_reactions) {
    const std::string reactions = co_await reactions_block(
        state.pool, session_id, user_message_id, !state.config->chat_noise_cancellation_disabled);
    system_prompt += reactions;
  }

  const bool compatible =
      core::pair_read(message.affinity_scope, input.affinity.chemistry_score()).compatible;
  system_prompt += user_action_block(input, message, plan, compatible);

  auto injected = injected_history(*history, pointer(insights), *state.config, session_id,
                                   user_message_id, compatible);
  co_return ReplyRequest{
      .request = assemble_chat_request(std::move(resolved), std::move(system_prompt),
                                       std::move(injected), pointer(message.audit)),
      .injected_tags = tags_of(traits),
  };
}

asio::awaitable<ReplyRequest>
build_emotional_system_request(AppState state, core::DecisionInput input, core::ActionPlan plan,
                               core::Uuid user_id, core::Uuid instance_id, prompt::NowContext now,
                               turn::TurnFacts facts, core::Tone tone) {
  const core::Event::UserMessage message = sent_message(input.event);
  llm::model_config::ResolvedModel resolved =
      state.model_config->resolve(handlers::CHAT_TASK, message.tier);
  const std::vector<core::PromptTrait> traits = kept_traits(message, resolved);

  const bool relationship_on = std::get<2>(resolve(message.memory_scope));
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto episodes =
      co_await handlers::load_recent_episodes(state, instance_id, relationship_on);
  const auto shared_memories = relationship_context::render_shared_memories(
      pointer(episodes), {}, now.user_timezone.value_or(core::tz::Zone::from_name("UTC").value()),
      relationship_context::SHARED_MEMORIES_BUDGET_CHARS);
  // Fragments and episodes are recalled by a query embedding, which this request has none of.
  const auto world = co_await fetch_world_context(state, user_id, instance_id, std::nullopt);
  const auto stories = co_await fetch_stories_context(state, user_id, instance_id, std::nullopt);
  std::optional<character_insight::CharacterInsightsRow> insights;
  if (!state.config->chat_noise_cancellation_disabled) {
    insights = co_await load_character_insights(state.pool, instance_id);
  }
  const auto character_state = shown_insights(state, std::move(insights));

  const std::optional<std::string> outfit =
      facts.reply_outfit(plan, facts.carried_outfit(state.model_config->wardrobe_enabled()));
  const prompt::PromptInputs shown{
      .persona = input.persona,
      .reply_mode = plan.reply_mode,
      .clothing = outfit,
      .prompt_traits = traits,
      .world = pointer(world),
      .stories = pointer(stories),
      .quote = pointer(message.quote),
      .character_state = pointer(character_state),
      .now = now,
      .body_state = facts.body_state,
      .needs = facts.needs,
      .event = &facts.event_lines,
      .shared_memories = shared_memories,
  };
  std::string system_prompt;
  if (tone == core::Tone::Drowsy) {
    system_prompt = prompt::build_drowsy_prompt(shown, input.affinity, message.affinity_scope);
  } else if (tone == core::Tone::Erotic) {
    system_prompt = prompt::build_erotic_prompt(shown, input.affinity, message.affinity_scope);
  } else {
    system_prompt = prompt::build_emotional_prompt(shown);
  }
  co_return ReplyRequest{
      .request = assemble_chat_request(std::move(resolved), std::move(system_prompt), {},
                                       pointer(message.audit)),
      .injected_tags = tags_of(traits),
  };
}

asio::awaitable<std::expected<ReplyRequest, AppError>>
build_emotional_reply_request(AppState state, core::DecisionInput input, core::ActionPlan plan,
                              core::Uuid session_id, core::Uuid user_id, core::Uuid instance_id,
                              core::Uuid user_message_id, prompt::NowContext now,
                              turn::TurnFacts facts, core::Tone tone) {
  const core::Event::UserMessage message = sent_message(input.event);
  const bool compatible =
      core::pair_read(message.affinity_scope, input.affinity.chemistry_score()).compatible;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  ReplyRequest reply = co_await build_emotional_system_request(state, input, plan, user_id,
                                                               instance_id, now, facts, tone);
  reply.request.messages.front().content += user_action_block(input, message, plan, compatible);

  const auto rows = co_await chat::history_up_to(state.pool, session_id, user_message_id, 1);
  if (!rows) {
    co_return std::unexpected(AppError::sqlx(rows.error()));
  }
  bool driving = false;
  for (repetition::Injected& row : handlers::model_facing_history(*rows, false, compatible)) {
    if (row.id == user_message_id && row.role == "user") {
      reply.request.messages.push_back(
          {.role = std::move(row.role), .content = std::move(row.text)});
      driving = true;
    }
  }
  if (!driving) {
    // A driving row that is not in this session: the event's own text behind the same marker.
    std::optional<core::Undress> undress;
    if (message.action) {
      undress = core::fkk_undress(*message.action, message.fkk, compatible);
    }
    reply.request.messages.push_back({
        .role = "user",
        .content = prompt::user_text_with_action(pointer(message.action), undress, message.content),
    });
  }
  co_return reply;
}

} // namespace eros::server::pipeline
