// SPDX-License-Identifier: MIT
// `ModelConfig::resolve` and the resolvers of the output and input filters, the display override
// and the tone and input-filter probabilities of `model_config.rs`.

#include "eros/llm/model_config.hpp"

#include "model_config_internal.hpp"

#include "eros/core/text.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::detail {

const model_config::TaskConfig* find_task(const model_config::ModelConfig& config,
                                          std::string_view name) {
  const auto found = config.tasks.find(std::string{name});
  return found == config.tasks.end() ? nullptr : &found->second;
}

void truncate_list(std::vector<std::string>& list, std::uint32_t length) {
  if (list.size() > length) {
    list.erase(list.begin() + static_cast<std::ptrdiff_t>(length), list.end());
  }
}

} // namespace eros::llm::detail

namespace eros::llm::model_config {

namespace {

// The tier block `name` of `task`, when there is a task and a tier name and the task has the tier.
const TierConfig* find_tier(const TaskConfig* task, std::optional<std::string_view> name) {
  if (task == nullptr || !name) {
    return nullptr;
  }
  const auto found = task->tiers.find(std::string{*name});
  return found == task->tiers.end() ? nullptr : &found->second;
}

// `chat_companion`, whose block holds the task-level switches of the filters and the tones.
const TaskConfig* chat_companion(const ModelConfig& config) {
  return detail::find_task(config, "chat_companion");
}

// The plain string of a `filter_prompt`; a variant shape, or none, reads as unset.
std::optional<std::string_view> plain_prompt(const std::optional<PromptSpec>& spec) {
  return spec ? spec->as_plain() : std::nullopt;
}

} // namespace

ResolvedModel ModelConfig::resolve(std::string_view task,
                                   std::optional<std::string_view> tier) const {
  const TaskConfig* task_cfg = detail::find_task(*this, task);
  const TierConfig* tier_cfg = find_tier(task_cfg, tier);

  // Primary model: the winning spec by precedence (tier, task default block,
  // `defaults.fallback_model`, compiled-in), then `select()` of a concrete id from it. An empty
  // spec yields none and falls through. Each level is read only when the ones above gave nothing,
  // so that a round-robin cursor moves only where a model is selected from it.
  std::optional<std::string> picked;
  if (tier_cfg != nullptr && tier_cfg->model) {
    picked = tier_cfg->model->select();
  }
  if (!picked && task_cfg != nullptr) {
    picked = task_cfg->model.select();
  }
  if (!picked) {
    picked = defaults.fallback_model;
  }
  std::string model = picked ? std::move(*picked) : std::string{detail::FALLBACK_MODEL};

  // fallback: the tier's (even empty), else the task's (even empty), else the singleton of
  // `defaults`.
  std::vector<std::string> fallback_model;
  if (tier_cfg != nullptr && tier_cfg->fallback) {
    fallback_model = FallbackSpec{*tier_cfg->fallback}.into_vec();
  } else if (task_cfg != nullptr && task_cfg->fallback) {
    fallback_model = FallbackSpec{*task_cfg->fallback}.into_vec();
  } else if (defaults.fallback_model) {
    fallback_model.push_back(*defaults.fallback_model);
  }
  // A just-failed primary in its own fallback chain is a wasted retry.
  std::erase(fallback_model, model);

  // allow_traits: the tier's, else the task's, else none.
  std::optional<std::vector<std::string>> allow_traits;
  if (tier_cfg != nullptr && tier_cfg->allow_traits) {
    allow_traits = tier_cfg->allow_traits;
  } else if (task_cfg != nullptr) {
    allow_traits = task_cfg->allow_traits;
  }

  std::optional<double> task_temperature;
  std::optional<std::uint32_t> task_max_tokens;
  Sampling sampling;
  if (task_cfg != nullptr) {
    task_temperature = task_cfg->temperature;
    task_max_tokens = task_cfg->max_tokens;
    // Task-level only (tiers inherit; no `[defaults]` fallback). None omits the wire param.
    sampling = Sampling{
        .top_p = task_cfg->top_p,
        .frequency_penalty = task_cfg->frequency_penalty,
        .presence_penalty = task_cfg->presence_penalty,
        .repetition_penalty = task_cfg->repetition_penalty,
    };
  }
  const double temperature = task_temperature.value_or(
      defaults.fallback_temperature.value_or(detail::FALLBACK_TEMPERATURE));
  const std::uint32_t max_tokens =
      task_max_tokens.value_or(defaults.fallback_max_tokens.value_or(detail::FALLBACK_MAX_TOKENS));

  // retry_depth: the tier's, else the task's, else 2. The fallback is cut to it, so that a caller
  // never needs to cap the chain.
  std::uint32_t retry_depth = 2;
  if (tier_cfg != nullptr && tier_cfg->retry_depth) {
    retry_depth = *tier_cfg->retry_depth;
  } else if (task_cfg != nullptr && task_cfg->retry_depth) {
    retry_depth = *task_cfg->retry_depth;
  }
  detail::truncate_list(fallback_model, retry_depth);

  return ResolvedModel{
      .model = std::move(model),
      .fallback_model = std::move(fallback_model),
      .temperature = temperature,
      .sampling = sampling,
      .max_tokens = max_tokens,
      .allow_traits = std::move(allow_traits),
      .retry_depth = retry_depth,
  };
}

std::optional<DisplayOverride> ModelConfig::display_override(std::string_view task) const {
  const TaskConfig* task_cfg = detail::find_task(*this, task);
  return task_cfg != nullptr ? task_cfg->model_name_display_override : std::nullopt;
}

bool ModelConfig::output_filter_enabled(std::string_view task,
                                        std::optional<std::string_view> tier) const {
  const TaskConfig* task_cfg = detail::find_task(*this, task);
  const TierConfig* tier_cfg = find_tier(task_cfg, tier);
  if (tier_cfg != nullptr && tier_cfg->output_filter) {
    return *tier_cfg->output_filter;
  }
  return task_cfg != nullptr && task_cfg->output_filter.value_or(false);
}

std::optional<ResolvedOutputFilter>
ModelConfig::resolve_output_filter(std::optional<std::string_view> tier) const {
  constexpr std::string_view FILTER_TASK = "chat_output_filter";
  if (!output_filter_enabled("chat_companion", tier)) {
    return std::nullopt;
  }
  const TaskConfig* task_cfg = detail::find_task(*this, FILTER_TASK);
  if (task_cfg == nullptr) {
    return std::nullopt;
  }
  const TierConfig* tier_cfg = find_tier(task_cfg, tier);

  // filter_prompt, trigger, timing: the tier's, else the default block's.
  std::optional<std::string_view> prompt;
  if (tier_cfg != nullptr) {
    prompt = plain_prompt(tier_cfg->filter_prompt);
  }
  if (!prompt) {
    prompt = plain_prompt(task_cfg->filter_prompt);
  }
  std::string filter_prompt{prompt.value_or(std::string_view{})};
  if (core::trim(filter_prompt).empty()) {
    return std::nullopt; // no usable instruction: inert
  }
  OutputFilterTrigger trigger;
  if (tier_cfg != nullptr && tier_cfg->trigger) {
    trigger = *tier_cfg->trigger;
  } else if (task_cfg->trigger) {
    trigger = *task_cfg->trigger;
  }
  FilterTiming timing = FilterTiming::AfterExtract;
  if (tier_cfg != nullptr && tier_cfg->timing) {
    timing = *tier_cfg->timing;
  } else if (task_cfg->timing) {
    timing = *task_cfg->timing;
  }
  // Default 1: the primary and the first fallback only.
  std::uint32_t retry_depth = 1;
  if (tier_cfg != nullptr && tier_cfg->retry_depth) {
    retry_depth = *tier_cfg->retry_depth;
  } else if (task_cfg->retry_depth) {
    retry_depth = *task_cfg->retry_depth;
  }

  // model, fallback, temperature and max_tokens come from `resolve`. It cut the fallback to its
  // own retry_depth; this one's may differ.
  ResolvedModel resolved = resolve(FILTER_TASK, tier);
  detail::truncate_list(resolved.fallback_model, retry_depth);
  return ResolvedOutputFilter{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .filter_prompt = std::move(filter_prompt),
      .trigger = std::move(trigger),
      .timing = timing,
      .retry_depth = retry_depth,
      .sampling = resolved.sampling,
  };
}

double ModelConfig::input_filter_probability() const {
  const TaskConfig* task_cfg = chat_companion(*this);
  return task_cfg != nullptr && task_cfg->input_filter ? task_cfg->input_filter->_0 : 0.0;
}

double ModelConfig::tone_emotional_probability() const {
  const TaskConfig* task_cfg = chat_companion(*this);
  return task_cfg != nullptr && task_cfg->tones ? task_cfg->tones->emotional : 0.0;
}

double ModelConfig::tone_focused_probability() const {
  const TaskConfig* task_cfg = chat_companion(*this);
  return task_cfg != nullptr && task_cfg->tones ? task_cfg->tones->focused : 0.0;
}

double ModelConfig::tone_erotic_probability() const {
  const TaskConfig* task_cfg = chat_companion(*this);
  return task_cfg != nullptr && task_cfg->tones ? task_cfg->tones->erotic : 0.0;
}

double ModelConfig::tone_mean_probability() const {
  const TaskConfig* task_cfg = chat_companion(*this);
  return task_cfg != nullptr && task_cfg->tones ? task_cfg->tones->mean : 0.0;
}

double ModelConfig::tone_drowsy_probability() const {
  const TaskConfig* task_cfg = chat_companion(*this);
  return task_cfg != nullptr && task_cfg->tones ? task_cfg->tones->drowsy : 0.0;
}

bool ModelConfig::input_filter_enabled() const { return input_filter_probability() > 0.0; }

std::optional<ResolvedInputFilter> ModelConfig::resolve_input_filter() const {
  constexpr std::string_view FILTER_TASK = "chat_input_filter";
  const double probability = input_filter_probability();
  if (probability <= 0.0) {
    return std::nullopt;
  }
  const TaskConfig* task_cfg = detail::find_task(*this, FILTER_TASK);
  if (task_cfg == nullptr) {
    return std::nullopt;
  }
  std::string filter_prompt =
      detail::plain_or_empty(task_cfg->filter_prompt ? &*task_cfg->filter_prompt : nullptr);
  if (core::trim(filter_prompt).empty()) {
    return std::nullopt;
  }
  const std::uint32_t retry_depth = task_cfg->retry_depth.value_or(1);
  ResolvedModel resolved = resolve(FILTER_TASK, std::nullopt);
  detail::truncate_list(resolved.fallback_model, retry_depth);
  return ResolvedInputFilter{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .filter_prompt = std::move(filter_prompt),
      .retry_depth = retry_depth,
      .probability = probability,
      .sampling = resolved.sampling,
  };
}

} // namespace eros::llm::model_config
