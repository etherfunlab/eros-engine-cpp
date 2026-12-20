// SPDX-License-Identifier: MIT
// The per-task resolvers of `model_config.rs`, first half: image describe (`chat_vision`) to
// product Q&A, with the boot checks of those tasks and the side-effect-free `*_enabled` probes.

#include "eros/llm/model_config.hpp"

#include "model_config_internal.hpp"

#include "eros/core/rust_format.hpp"
#include "eros/core/text.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace eros::llm::model_config {

namespace {

// The `filter_prompt` of a task block as a plain string; a variant shape, or none, is `""`.
std::string plain_prompt_of(const TaskConfig& task) {
  return detail::plain_or_empty(task.filter_prompt ? &*task.filter_prompt : nullptr);
}

bool is_blank(std::string_view text) { return core::trim(text).empty(); }

// Whether the task block `task` is there with a plain `filter_prompt` that is not blank.
bool prompt_set(const ModelConfig& config, std::string_view task) {
  const TaskConfig* task_cfg = detail::find_task(config, task);
  return task_cfg != nullptr && !is_blank(plain_prompt_of(*task_cfg));
}

// `resolve(task, None)` with the fallback cut to `retry_depth`.
ResolvedModel resolve_cut(const ModelConfig& config, std::string_view task,
                          std::uint32_t retry_depth) {
  ResolvedModel resolved = config.resolve(task, std::nullopt);
  detail::truncate_list(resolved.fallback_model, retry_depth);
  return resolved;
}

// The boot gate of a task whose `model` must be one fixed, non-empty id.
std::expected<void, std::string> validate_fixed_model(const ModelConfig& config,
                                                      std::string_view task) {
  const TaskConfig* task_cfg = detail::find_task(config, task);
  if (task_cfg == nullptr) {
    return {};
  }
  const auto* fixed = std::get_if<ModelSpec::Fixed>(&task_cfg->model.value);
  if (fixed == nullptr) {
    return std::unexpected("[tasks." + std::string{task} +
                           "].model must be a single fixed id (no round-robin array or weighted "
                           "table)");
  }
  if (is_blank(fixed->_0)) {
    return std::unexpected("[tasks." + std::string{task} +
                           "].model must be set to a single model id");
  }
  return {};
}

std::optional<ResolvedScene> resolve_scene(const ModelConfig& config, std::string_view task) {
  if (!prompt_set(config, task)) {
    return std::nullopt;
  }
  const TaskConfig* task_cfg = detail::find_task(config, task);
  std::string prompt = plain_prompt_of(*task_cfg);
  const std::uint32_t retry_depth = task_cfg->retry_depth.value_or(1);
  ResolvedModel resolved = resolve_cut(config, task, retry_depth);
  return ResolvedScene{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .prompt = std::move(prompt),
      .retry_depth = retry_depth,
      .sampling = resolved.sampling,
  };
}

} // namespace

std::optional<ResolvedVision> ModelConfig::resolve_vision() const {
  constexpr std::string_view VISION_TASK = "chat_vision";
  const TaskConfig* task_cfg = detail::find_task(*this, VISION_TASK);
  if (task_cfg == nullptr) {
    return std::nullopt;
  }
  std::string describe_prompt = plain_prompt_of(*task_cfg);
  if (is_blank(describe_prompt)) {
    return std::nullopt;
  }
  const std::uint32_t retry_depth = task_cfg->retry_depth.value_or(1);
  ResolvedModel resolved = resolve_cut(*this, VISION_TASK, retry_depth);
  return ResolvedVision{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .describe_prompt = std::move(describe_prompt),
      .retry_depth = retry_depth,
      .sampling = resolved.sampling,
  };
}

std::optional<ResolvedVoice> ModelConfig::resolve_voice() const {
  constexpr std::string_view VOICE_TASK = "chat_voice";
  const TaskConfig* task_cfg = detail::find_task(*this, VOICE_TASK);
  if (task_cfg == nullptr) {
    return std::nullopt;
  }
  const bool audio_tags = task_cfg->tts_audio_tags.value_or(false);
  const bool recall = task_cfg->recall.value_or(true);
  std::string directive = plain_prompt_of(*task_cfg);
  if (is_blank(directive)) {
    directive = audio_tags ? std::string{detail::VOICE_SPEECH_BASE_AUDIO_TAGS}
                           : std::string{DEFAULT_VOICE_DIRECTIVE};
  }
  if (audio_tags) {
    directive += "\n\n";
    directive += AUDIO_TAGS_ADDENDUM;
  }
  ResolvedModel resolved = resolve(VOICE_TASK, std::nullopt);
  return ResolvedVoice{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .directive = std::move(directive),
      .recall = recall,
      .sampling = resolved.sampling,
  };
}

std::expected<void, std::string> ModelConfig::validate_voice_model() const {
  return validate_fixed_model(*this, "chat_voice");
}

std::optional<ResolvedSpeech> ModelConfig::resolve_speech() const {
  constexpr std::string_view SPEECH_TASK = "chat_speech";
  const TaskConfig* task_cfg = detail::find_task(*this, SPEECH_TASK);
  if (task_cfg == nullptr) {
    return std::nullopt;
  }
  std::string base = plain_prompt_of(*task_cfg);
  if (is_blank(base)) {
    base = DEFAULT_SPEECH_BASE;
  }
  ResolvedModel resolved = resolve(SPEECH_TASK, std::nullopt);
  return ResolvedSpeech{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .sampling = resolved.sampling,
      .base = std::move(base),
  };
}

std::expected<void, std::string> ModelConfig::validate_speech_model() const {
  return validate_fixed_model(*this, "chat_speech");
}

std::optional<ResolvedPde> ModelConfig::resolve_pde() const {
  constexpr std::string_view PDE_TASK = "pde_decision";
  const TaskConfig* task_cfg = detail::find_task(*this, PDE_TASK);
  if (task_cfg == nullptr) {
    return std::nullopt;
  }
  std::string decision_prompt = plain_prompt_of(*task_cfg);
  if (is_blank(decision_prompt)) {
    return std::nullopt;
  }
  const std::uint32_t retry_depth = task_cfg->retry_depth.value_or(1);
  ResolvedModel resolved = resolve_cut(*this, PDE_TASK, retry_depth);
  return ResolvedPde{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .decision_prompt = std::move(decision_prompt),
      .retry_depth = retry_depth,
      .structured_output = task_cfg->structured_output.value_or(true),
      .sampling = resolved.sampling,
      .timeout =
          detail::duration_from_secs(task_cfg->timeout_secs.value_or(DEFAULT_PDE_TIMEOUT_SECS)),
  };
}

std::optional<ResolvedGroupDirector> ModelConfig::resolve_group_director() const {
  constexpr std::string_view TASK = "group_director";
  const TaskConfig* task_cfg = detail::find_task(*this, TASK);
  if (task_cfg == nullptr) {
    return std::nullopt;
  }
  std::string director_prompt = plain_prompt_of(*task_cfg);
  if (is_blank(director_prompt)) {
    return std::nullopt;
  }
  const std::uint32_t retry_depth = task_cfg->retry_depth.value_or(1);
  ResolvedModel resolved = resolve_cut(*this, TASK, retry_depth);
  return ResolvedGroupDirector{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .director_prompt = std::move(director_prompt),
      .structured_output = task_cfg->structured_output.value_or(true),
      .sampling = resolved.sampling,
  };
}

std::expected<void, std::string> ModelConfig::validate_group_director_prompt() const {
  const TaskConfig* task_cfg = detail::find_task(*this, "group_director");
  if (task_cfg != nullptr && is_blank(plain_prompt_of(*task_cfg))) {
    return std::unexpected(
        "[tasks.group_director] is present but its filter_prompt is unset — eros-engine refuses to "
        "boot. Set a filter_prompt, or remove the [tasks.group_director] section so every group "
        "member answers in join order.");
  }
  return {};
}

std::expected<void, std::string> ModelConfig::validate_pde_timeout() const {
  const TaskConfig* task_cfg = detail::find_task(*this, "pde_decision");
  if (task_cfg == nullptr || !task_cfg->timeout_secs) {
    return {};
  }
  const std::uint64_t seconds = *task_cfg->timeout_secs;
  if (seconds == 0) {
    return std::unexpected(
        "[tasks.pde_decision].timeout_secs = 0 — the judge would time out on every turn and "
        "always fall back to the rule engine; eros-engine refuses to boot. Remove the key "
        "(default 15) or set a positive number of seconds.");
  }
  if (seconds > 3600) {
    return std::unexpected("[tasks.pde_decision].timeout_secs = " + std::to_string(seconds) +
                           " is out of range 1..=3600 — it is beyond any turn's budget (an hour "
                           "is the cap); eros-engine refuses to boot.");
  }
  return {};
}

std::optional<ResolvedProductQa> ModelConfig::resolve_product_qa() const {
  constexpr std::string_view PRODUCT_QA_TASK = "chat_product_qa";
  const TaskConfig* task_cfg = detail::find_task(*this, PRODUCT_QA_TASK);
  if (task_cfg == nullptr) {
    return std::nullopt;
  }
  std::string answer_prompt = plain_prompt_of(*task_cfg);
  if (is_blank(answer_prompt)) {
    return std::nullopt;
  }
  const std::uint32_t retry_depth = task_cfg->retry_depth.value_or(1);
  ResolvedModel resolved = resolve_cut(*this, PRODUCT_QA_TASK, retry_depth);
  return ResolvedProductQa{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .answer_prompt = std::move(answer_prompt),
      .retry_depth = retry_depth,
      .sampling = resolved.sampling,
  };
}

bool ModelConfig::product_qa_enabled() const { return prompt_set(*this, "chat_product_qa"); }

bool ModelConfig::pde_enabled() const { return prompt_set(*this, "pde_decision"); }

bool ModelConfig::wardrobe_prompt_set() const { return prompt_set(*this, WARDROBE_TASK); }

bool ModelConfig::wardrobe_enabled() const {
  return wardrobe_prompt_set() && has_task("chat_image_prompt_compose");
}

std::optional<ResolvedWardrobe> ModelConfig::resolve_wardrobe() const {
  if (!wardrobe_enabled()) {
    return std::nullopt;
  }
  const TaskConfig* task_cfg = detail::find_task(*this, WARDROBE_TASK);
  std::string steward_prompt = plain_prompt_of(*task_cfg);
  const std::uint32_t retry_depth = task_cfg->retry_depth.value_or(1);
  ResolvedModel resolved = resolve_cut(*this, WARDROBE_TASK, retry_depth);
  return ResolvedWardrobe{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .steward_prompt = std::move(steward_prompt),
      .retry_depth = retry_depth,
      .sampling = resolved.sampling,
  };
}

bool ModelConfig::reaction_enabled() const { return prompt_set(*this, REACTION_TASK); }

std::optional<ResolvedReaction> ModelConfig::resolve_reaction() const {
  if (!reaction_enabled()) {
    return std::nullopt;
  }
  const TaskConfig* task_cfg = detail::find_task(*this, REACTION_TASK);
  std::string prompt = plain_prompt_of(*task_cfg);
  const std::uint32_t retry_depth = task_cfg->retry_depth.value_or(1);
  const double probability = task_cfg->probability.value_or(DEFAULT_REACTION_PROBABILITY);
  ResolvedModel resolved = resolve_cut(*this, REACTION_TASK, retry_depth);
  return ResolvedReaction{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .prompt = std::move(prompt),
      .probability = probability,
      .sampling = resolved.sampling,
  };
}

std::optional<ResolvedVideoPromptCompose> ModelConfig::resolve_video_prompt_compose() const {
  const TaskConfig* task_cfg = detail::find_task(*this, VIDEO_PROMPT_COMPOSE_TASK);
  if (task_cfg == nullptr) {
    return std::nullopt;
  }
  const std::string plain = plain_prompt_of(*task_cfg);
  const std::string_view trimmed = core::trim(plain);
  const std::string prompt =
      trimmed.empty() ? std::string{DEFAULT_VIDEO_PROMPT} : std::string{trimmed};
  const std::uint32_t retry_depth = task_cfg->retry_depth.value_or(1);
  const auto timeout =
      detail::duration_from_secs(task_cfg->timeout_secs.value_or(DEFAULT_VIDEO_TIMEOUT_SECS));
  ResolvedModel resolved = resolve_cut(*this, VIDEO_PROMPT_COMPOSE_TASK, retry_depth);
  return ResolvedVideoPromptCompose{
      .model = std::move(resolved.model),
      .fallback_model = std::move(resolved.fallback_model),
      .temperature = resolved.temperature,
      .max_tokens = resolved.max_tokens,
      .prompt = prompt,
      .timeout = timeout,
      .sampling = resolved.sampling,
  };
}

std::optional<std::chrono::nanoseconds> ModelConfig::video_prompt_compose_budget() const {
  const TaskConfig* task_cfg = detail::find_task(*this, VIDEO_PROMPT_COMPOSE_TASK);
  if (task_cfg == nullptr) {
    return std::nullopt;
  }
  const std::uint64_t attempts = 1 + std::uint64_t{task_cfg->retry_depth.value_or(1)};
  const std::uint64_t timeout = task_cfg->timeout_secs.value_or(DEFAULT_VIDEO_TIMEOUT_SECS);
  // The product wraps at 2^64, as it does in upstream's release build.
  return detail::duration_from_secs(attempts * timeout);
}

std::expected<void, std::string> ModelConfig::validate_video_prompt_compose() const {
  const TaskConfig* task_cfg = detail::find_task(*this, VIDEO_PROMPT_COMPOSE_TASK);
  if (task_cfg == nullptr || !task_cfg->timeout_secs) {
    return {};
  }
  const std::uint64_t seconds = *task_cfg->timeout_secs;
  if (seconds < 1 || seconds > 3600) {
    return std::unexpected("[tasks." + std::string{VIDEO_PROMPT_COMPOSE_TASK} +
                           "].timeout_secs = " + std::to_string(seconds) +
                           " is out of range 1..=3600; eros-engine refuses to boot. Remove the "
                           "key (default " +
                           std::to_string(DEFAULT_VIDEO_TIMEOUT_SECS) +
                           ") or set a number of seconds in range.");
  }
  return {};
}

std::expected<void, std::string> ModelConfig::validate_reaction() const {
  const TaskConfig* task_cfg = detail::find_task(*this, REACTION_TASK);
  if (task_cfg == nullptr || !task_cfg->probability) {
    return {};
  }
  const double probability = *task_cfg->probability;
  if (!std::isfinite(probability) || probability < 0.0 || probability > 1.0) {
    return std::unexpected("[tasks]." + std::string{REACTION_TASK} +
                           ".probability: must be in [0.0, 1.0], got " +
                           core::f64_display(probability));
  }
  return {};
}

bool ModelConfig::scene_director_enabled() const { return prompt_set(*this, SCENE_DIRECTOR_TASK); }

bool ModelConfig::scene_secretary_enabled() const {
  return prompt_set(*this, SCENE_SECRETARY_TASK);
}

std::optional<ResolvedScene> ModelConfig::resolve_scene_director() const {
  return resolve_scene(*this, SCENE_DIRECTOR_TASK);
}

std::optional<ResolvedScene> ModelConfig::resolve_scene_secretary() const {
  return resolve_scene(*this, SCENE_SECRETARY_TASK);
}

std::expected<void, std::string> ModelConfig::validate_product_qa_prompt() const {
  constexpr std::string_view PRODUCT_QA_TASK = "chat_product_qa";
  if (has_task(PRODUCT_QA_TASK) && !product_qa_enabled()) {
    return std::unexpected(
        "[tasks." + std::string{PRODUCT_QA_TASK} +
        "] is present but its filter_prompt is unset — eros-engine refuses to boot. Set a "
        "filter_prompt (product docs + answering rules), or remove the [tasks." +
        std::string{PRODUCT_QA_TASK} + "] section to disable product_qa.");
  }
  return {};
}

bool ModelConfig::has_task(std::string_view name) const {
  return tasks.contains(std::string{name});
}

} // namespace eros::llm::model_config
