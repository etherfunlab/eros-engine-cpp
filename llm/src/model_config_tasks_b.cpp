// SPDX-License-Identifier: MIT
// The per-task resolvers of `model_config.rs`, second half: the image composers to the world
// tasks, and the private name lists the boot checks read.

#include "eros/llm/model_config.hpp"

#include "model_config_internal.hpp"

#include "eros/core/text.hpp"
#include "eros/llm/provider.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace eros::llm::detail {

std::optional<BodyTaskWarning> body_rule_task_warning(std::string_view task) {
  const auto listed = [task](const auto& names) {
    return std::ranges::find(names, task) != names.end();
  };
  if (listed(BODY_UNSUPPORTED_TASKS)) {
    return BodyTaskWarning::Unsupported;
  }
  if (!listed(model_config::KNOWN_CHAT_TASKS) && !listed(BODY_SUPPORTED_NON_CHAT_TASKS)) {
    return BodyTaskWarning::Unknown;
  }
  return std::nullopt;
}

std::optional<model_config::ResolvedExtract>
resolve_extract(const model_config::ModelConfig& config, std::string_view task) {
  const model_config::TaskConfig* task_cfg = find_task(config, task);
  if (task_cfg == nullptr) {
    return std::nullopt;
  }
  std::string extract_prompt =
      plain_or_empty(task_cfg->filter_prompt ? &*task_cfg->filter_prompt : nullptr);
  if (core::trim(extract_prompt).empty()) {
    return std::nullopt;
  }
  model_config::ResolvedModel resolved = config.resolve(task, std::nullopt);
  return model_config::ResolvedExtract{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .extract_prompt = std::move(extract_prompt),
      .retry_depth = resolved.retry_depth,
      .sampling = resolved.sampling,
  };
}

} // namespace eros::llm::detail

namespace eros::llm::model_config {

namespace {

// The composer behind `resolve_image_prompt_compose` and `resolve_image_edit_compose`. The chain
// and parameters are `chain_task`'s; `spec` is the `filter_prompt` the variant selects from (the
// edit composer's own, none when it has no block or no prompt).
ResolvedImagePromptCompose compose(const ModelConfig& config, std::string_view chain_task,
                                   const PromptSpec* spec, std::optional<std::string_view> variant,
                                   std::string_view default_prompt) {
  const std::optional<std::string_view> selected =
      spec != nullptr ? spec->select(variant) : std::nullopt;
  // Audit value, not derivable from `selected` alone: `Plain` selects whatever the variant, but has
  // no variant selection to audit.
  std::optional<std::string> variant_key;
  if (spec != nullptr && !std::holds_alternative<PromptSpec::Plain>(spec->value) && selected &&
      variant) {
    variant_key = std::string{*variant};
  }
  // `trim`/`is_empty` is what makes a blank plain `filter_prompt` fall through to the built-in
  // prompt.
  const std::string_view trimmed = selected ? core::trim(*selected) : std::string_view{};
  std::string compose_prompt = trimmed.empty() ? std::string{default_prompt} : std::string{trimmed};
  const std::uint32_t retry_depth = detail::find_task(config, chain_task)->retry_depth.value_or(1);
  ResolvedModel resolved = config.resolve(chain_task, std::nullopt);
  detail::truncate_list(resolved.fallback_model, retry_depth);
  return ResolvedImagePromptCompose{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .compose_prompt = std::move(compose_prompt),
      .retry_depth = retry_depth,
      .variant_key = std::move(variant_key),
      .sampling = resolved.sampling,
  };
}

// The `filter_prompt` of a task block, null when it has none.
const PromptSpec* prompt_of(const TaskConfig& task) {
  return task.filter_prompt ? &*task.filter_prompt : nullptr;
}

// A client-supplied variant as the composers read it: trimmed, and none when blank.
std::optional<std::string_view> trimmed_variant(std::optional<std::string_view> variant) {
  if (!variant) {
    return std::nullopt;
  }
  const std::string_view trimmed = core::trim(*variant);
  return trimmed.empty() ? std::nullopt : std::optional{trimmed};
}

// An embedding target on `route`.
EmbedTarget target_on(std::string model, EmbedRoute route) {
  return EmbedTarget{.model = std::move(model), .route = std::move(route)};
}

// The target of one embedding slug: the bare model id and where the call goes.
EmbedTarget embed_target(std::string_view slug) {
  const auto split = provider::split_model_slug(slug);
  if (!split) {
    // Unreachable after boot validation, which walked every slug.
    return target_on(std::string{slug}, EmbedRoute{EmbedRoute::Voyage{}});
  }
  const auto& [bare, provider_name] = *split;
  if (!provider_name || *provider_name == "voyage") {
    return target_on(bare, EmbedRoute{EmbedRoute::Voyage{}});
  }
  if (*provider_name == "openrouter") {
    return target_on(bare, EmbedRoute{EmbedRoute::OpenRouter{}});
  }
  return target_on(bare, EmbedRoute{EmbedRoute::Custom{std::string{*provider_name}}});
}

// The `filter_prompt` of a task block as a plain string; a variant shape, or none, is `""`.
std::string plain_prompt_of(const TaskConfig& task) {
  return detail::plain_or_empty(prompt_of(task));
}

// A task block with the plain `filter_prompt` that makes it usable.
struct PromptedTask {
  const TaskConfig* config;
  std::string prompt;
};

// The block `task` and its prompt, none when the block is absent or the prompt is blank: the gate
// the world resolvers share.
std::optional<PromptedTask> with_prompt(const ModelConfig& config, std::string_view task) {
  const TaskConfig* task_cfg = detail::find_task(config, task);
  if (task_cfg == nullptr) {
    return std::nullopt;
  }
  std::string prompt = plain_prompt_of(*task_cfg);
  if (core::trim(prompt).empty()) {
    return std::nullopt;
  }
  return PromptedTask{.config = task_cfg, .prompt = std::move(prompt)};
}

} // namespace

std::optional<ResolvedImagePromptCompose>
ModelConfig::resolve_image_prompt_compose(std::optional<std::string_view> variant) const {
  constexpr std::string_view COMPOSE_TASK = "chat_image_prompt_compose";
  const TaskConfig* task_cfg = detail::find_task(*this, COMPOSE_TASK);
  if (task_cfg == nullptr) {
    return std::nullopt;
  }
  return compose(*this, COMPOSE_TASK, prompt_of(*task_cfg), trimmed_variant(variant),
                 detail::DEFAULT_COMPOSE_PROMPT);
}

std::optional<ResolvedImagePromptCompose>
ModelConfig::resolve_image_edit_compose(std::optional<std::string_view> variant) const {
  constexpr std::string_view EDIT_TASK = "chat_image_edit_compose";
  constexpr std::string_view COMPOSE_TASK = "chat_image_prompt_compose";
  // The chain comes from whichever block exists; the prompt only ever comes from the edit block.
  const TaskConfig* edit_cfg = detail::find_task(*this, EDIT_TASK);
  if (edit_cfg == nullptr && !has_task(COMPOSE_TASK)) {
    return std::nullopt;
  }
  return compose(*this, edit_cfg != nullptr ? EDIT_TASK : COMPOSE_TASK,
                 edit_cfg != nullptr ? prompt_of(*edit_cfg) : nullptr, trimmed_variant(variant),
                 detail::DEFAULT_EDIT_PROMPT);
}

bool ModelConfig::pde_ghosting_enabled() const {
  const TaskConfig* task_cfg = detail::find_task(*this, "pde_decision");
  return task_cfg == nullptr || task_cfg->ghosting.value_or(true);
}

ResolvedEmbedding ModelConfig::resolve_embedding() const {
  if (const TaskConfig* task = detail::find_task(*this, "embedding"); task != nullptr) {
    if (task->model_read && task->model_write) {
      EmbedTarget read = embed_target(*task->model_read);
      EmbedTarget write = embed_target(*task->model_write);
      return ResolvedEmbedding{.read = std::move(read), .write = std::move(write)};
    }
    if (const auto* fixed = std::get_if<ModelSpec::Fixed>(&task->model.value);
        fixed != nullptr && !fixed->_0.empty()) {
      const EmbedTarget one = embed_target(fixed->_0);
      return ResolvedEmbedding{.read = one, .write = one};
    }
  }
  const EmbedTarget fallback =
      target_on(std::string{detail::DEFAULT_EMBED_MODEL}, EmbedRoute{EmbedRoute::Voyage{}});
  return ResolvedEmbedding{.read = fallback, .write = fallback};
}

std::optional<ResolvedExtract> ModelConfig::resolve_insight_extract() const {
  return detail::resolve_extract(*this, "insight_extraction");
}

std::optional<ResolvedExtract> ModelConfig::resolve_dreaming_scan() const {
  return detail::resolve_extract(*this, DREAMING_SCAN_TASK);
}

std::optional<ResolvedModel> ModelConfig::resolve_arc_rewrite() const {
  if (!has_task(ARC_REWRITE_TASK)) {
    return std::nullopt;
  }
  return resolve(ARC_REWRITE_TASK, std::nullopt);
}

std::optional<ResolvedExtract> ModelConfig::resolve_character_insight_extract() const {
  return detail::resolve_extract(*this, "character_insight_extraction");
}

std::optional<ResolvedExtract> ModelConfig::resolve_user_insight_extract() const {
  return detail::resolve_extract(*this, "user_insight_extraction");
}

ResolvedModel ModelConfig::resolve_structuring(std::string_view stage2,
                                               std::string_view stage1) const {
  return resolve(has_task(stage2) ? stage2 : stage1, std::nullopt);
}

ResolvedModel ModelConfig::resolve_profile_rebuild() const {
  return resolve_structuring("profile_rebuild", "insight_extraction");
}

ResolvedModel ModelConfig::resolve_activity_judge() const {
  ResolvedModel resolved = resolve_structuring(ACTIVITY_JUDGE_TASK, "affinity_evaluation");
  resolved.max_tokens = std::max(resolved.max_tokens, ACTIVITY_JUDGE_MIN_TOKENS);
  return resolved;
}

std::optional<ResolvedWorldDirector> ModelConfig::resolve_world_director() const {
  constexpr std::string_view TASK = "world_director";
  auto gate = with_prompt(*this, TASK);
  if (!gate) {
    return std::nullopt;
  }
  const TaskConfig* task_cfg = gate->config;
  ResolvedModel resolved = resolve(TASK, std::nullopt);
  return ResolvedWorldDirector{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .director_prompt = std::move(gate->prompt),
      .retry_depth = resolved.retry_depth,
      .structured_output = task_cfg->structured_output.value_or(true),
      // Floored at 1: 0 would make the director eligible every sweeper tick, a cost footgun and not
      // a meaningful "run continuously" setting.
      .interval_hours = std::max<std::uint32_t>(task_cfg->interval_hours.value_or(24), 1),
      .retention_days = task_cfg->retention_days.value_or(30),
      .sampling = resolved.sampling,
  };
}

std::optional<ResolvedWorldComment> ModelConfig::resolve_world_comment() const {
  constexpr std::string_view TASK = "world_comment";
  auto gate = with_prompt(*this, TASK);
  if (!gate) {
    return std::nullopt;
  }
  const TaskConfig* task_cfg = gate->config;
  ResolvedModel resolved = resolve(TASK, std::nullopt);
  return ResolvedWorldComment{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .comment_prompt = std::move(gate->prompt),
      .retry_depth = resolved.retry_depth,
      .structured_output = task_cfg->structured_output.value_or(true),
      .round_secs = std::max<std::uint64_t>(task_cfg->round_secs.value_or(3600), 60),
      .sampling = resolved.sampling,
  };
}

std::optional<ResolvedWorldReply> ModelConfig::resolve_world_reply() const {
  // The least width of the reply-eligibility band (`window - debounce`), pinned to one town sweeper
  // tick (`TOWN_TICK` of the server's `world_town`). A narrower band falls between two 30 s scans,
  // so a `reply_window_secs` at or below `debounce_secs` would near-disable replies in silence
  // instead of surfacing the misconfiguration.
  constexpr std::uint64_t MIN_BAND_SECS = 30;

  constexpr std::string_view TASK = "world_reply";
  auto gate = with_prompt(*this, TASK);
  if (!gate) {
    return std::nullopt;
  }
  const TaskConfig* task_cfg = gate->config;
  ResolvedModel resolved = resolve(TASK, std::nullopt);
  const std::uint64_t debounce_secs = task_cfg->debounce_secs.value_or(90);
  const std::uint64_t configured_window = task_cfg->reply_window_secs.value_or(604'800);
  return ResolvedWorldReply{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .reply_prompt = std::move(gate->prompt),
      .retry_depth = resolved.retry_depth,
      .debounce_secs = debounce_secs,
      .thread_cooldown_secs = task_cfg->thread_cooldown_secs.value_or(600),
      .daily_cap = task_cfg->daily_cap.value_or(20),
      .reply_window_secs = std::max(configured_window, debounce_secs + MIN_BAND_SECS),
      .sampling = resolved.sampling,
  };
}

std::optional<ResolvedWorldStories> ModelConfig::resolve_world_stories_director() const {
  constexpr std::string_view TASK = "world_stories_director";
  auto gate = with_prompt(*this, TASK);
  if (!gate) {
    return std::nullopt;
  }
  const TaskConfig* task_cfg = gate->config;
  ResolvedModel resolved = resolve(TASK, std::nullopt);
  // The floors mirror `world_director`: 0 would fire every tick or empty the evidence window, cost
  // and behaviour footguns and not settings.
  const auto at_least_one = [](std::optional<std::uint32_t> value, std::uint32_t fallback) {
    return std::max<std::uint32_t>(value.value_or(fallback), 1);
  };
  return ResolvedWorldStories{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .director_prompt = std::move(gate->prompt),
      .retry_depth = resolved.retry_depth,
      .structured_output = task_cfg->structured_output.value_or(true),
      .interval_hours = at_least_one(task_cfg->interval_hours, 8),
      .retention_days = task_cfg->retention_days.value_or(30),
      .active_window_hours = at_least_one(task_cfg->active_window_hours, 72),
      .context_days = at_least_one(task_cfg->context_days, 7),
      .sampling = resolved.sampling,
  };
}

} // namespace eros::llm::model_config
