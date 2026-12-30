// SPDX-License-Identifier: MIT
#include "pipeline/reply_request.hpp"

#include "app_state.hpp"
#include "error.hpp"
#include "log.hpp"
#include "pipeline/activity.hpp"
#include "pipeline/handlers.hpp"
#include "pipeline/turn.hpp"
#include "prompt/anniversary.hpp"
#include "prompt/history_window.hpp"
#include "prompt/memory_hygiene.hpp"
#include "prompt/prompt.hpp"
#include "prompt/relationship_context.hpp"
#include "prompt/repetition.hpp"

#include "eros/core/debug_str.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/character_insight.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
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
namespace chat = store::repo::chat;
using log::kTarget;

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
// session when the driving row is not in it.
asio::awaitable<std::expected<std::vector<chat::ChatMessage>, store::Error>>
history_for(store::Pool pool, core::Uuid session_id, core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto rows =
      co_await chat::history_up_to(pool, session_id, user_message_id, handlers::HISTORY_WINDOW);
  if (rows && rows->empty()) {
    co_return co_await chat::history(pool, session_id, handlers::HISTORY_WINDOW, 0);
  }
  co_return std::move(rows);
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
                 const store::repo::character_insight::CharacterInsightsRow* insights,
                 const config::Env& config, const core::Uuid& session_id,
                 const core::Uuid& user_message_id) {
  const auto cancel = [&](std::vector<repetition::Injected> rows) {
    return handlers::apply_echo_cancellation(std::move(rows), user_message_id,
                                             config.chat_echo_cancellation_disabled, session_id);
  };
  if (config.chat_noise_cancellation_disabled) {
    return cancel(handlers::model_facing_history(history, false));
  }
  const std::size_t filled = history_window::filled_field_count(insights);
  const std::size_t extra = history_window::window_extra(filled);
  const auto assistant_before = std::ranges::count_if(
      history, [](const auto& m) { return !m.channel && m.role == "assistant"; });
  auto faced = handlers::model_facing_history(history, true);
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
                         turn::TurnFacts facts, bool carry_outfit) {
  // An event that is no user message reads as one that carries nothing, which is what upstream's
  // `_` arms give it.
  const core::Event::UserMessage none;
  const auto* const sent = std::get_if<core::Event::UserMessage>(&input.event.value);
  const core::Event::UserMessage& message = sent == nullptr ? none : *sent;

  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto session = co_await activity::turn_session(state.pool, session_id);
  if (!session) {
    co_return std::unexpected(AppError::sqlx(session.error()));
  }
  auto history = co_await history_for(state.pool, session_id, user_message_id);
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
  const auto [kept_traits, dropped_tags] =
      handlers::filter_traits(message.prompt_traits, resolved.allow_traits);
  if (!dropped_tags.empty()) {
    log::info(kTarget, std::format("prompt_traits: dropped tags not allowed for tier tier={} "
                                   "kept={} dropped_tags={}",
                                   core::json::debug_str(message.tier.value_or("<none>")),
                                   kept_traits.size(), debug_list(dropped_tags)));
  }

  std::vector<std::string> emotional_context;
  auto reasons = co_await store::repo::affinity::recent_emotional_reasons(
      state.pool, session->relationship, user_message_id, 1);
  if (reasons) {
    emotional_context = std::move(*reasons);
  } else {
    log::warn(kTarget, std::format("recent_emotional_reasons fetch failed; [emotional_context] "
                                   "omitted error={} session_id={}",
                                   to_string(reasons.error()), session->relationship.to_string()));
  }

  std::tie(profile_groups, relationship_facts) =
      memory_hygiene::prune_recalled(std::move(profile_groups), std::move(relationship_facts));

  std::optional<store::repo::character_insight::CharacterInsightsRow> insights;
  auto loaded = co_await store::repo::character_insight::load(state.pool, instance_id);
  if (loaded) {
    insights = std::move(*loaded);
  } else {
    log::warn(kTarget, std::format("character_insights load failed; [character_state] omitted "
                                   "error={} instance_id={}",
                                   to_string(loaded.error()), instance_id.to_string()));
  }
  const auto* const insights_row = insights ? &*insights : nullptr;

  const auto relationship_ctx = co_await handlers::load_relationship_context(
      state, instance_id, query_embedding, relationship_on);
  const auto shared_memories = relationship_context::render_shared_memories(
      relationship_ctx ? &*relationship_ctx : nullptr, relationship_facts,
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

  std::string system_prompt = prompt::build_prompt({
      .persona = input.persona,
      .profile_groups = profile_groups,
      .relationship_facts = relationship_facts,
      .affinity = &input.affinity,
      .hints = plan.context_hints,
      .reply_mode = plan.reply_mode,
      .clothing = outfit,
      .prompt_traits = kept_traits,
      .affinity_scope = message.affinity_scope,
      .emotional_context = emotional_context,
      .quote = message.quote ? &*message.quote : nullptr,
      .character_state = state.config->chat_noise_cancellation_disabled ? nullptr : insights_row,
      .nudges = plan.nudges,
      .now = now,
      .body_state = facts.body_state,
      .event = &facts.event_lines,
      .shared_memories = shared_memories,
      .anniversaries = anniversaries,
  });
  if (render_reactions) {
    const std::string reactions = co_await reactions_block(
        state.pool, session_id, user_message_id, !state.config->chat_noise_cancellation_disabled);
    system_prompt += reactions;
  }

  auto injected =
      injected_history(*history, insights_row, *state.config, session_id, user_message_id);
  std::vector<std::string> injected_tags;
  for (const core::PromptTrait& trait : kept_traits) {
    injected_tags.push_back(trait.tag);
  }
  co_return ReplyRequest{
      .request =
          assemble_chat_request(std::move(resolved), std::move(system_prompt), std::move(injected),
                                message.audit ? &*message.audit : nullptr),
      .injected_tags = std::move(injected_tags),
  };
}

} // namespace eros::server::pipeline
