// SPDX-License-Identifier: MIT
#include "support/golden_model_config.hpp"

#include "support/golden_json.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::testing {

namespace {

using core::Json;
using core::Value;
using namespace model_config;

Value opt_f64(const std::optional<double>& x) { return x ? golden_f64(*x) : Value(nullptr); }

Value opt_f32(const std::optional<float>& x) { return x ? golden_f32(*x) : Value(nullptr); }

// `null` for none, else the value as JSON (a string, a number, a bool or a list of strings).
template <class T> Value opt_plain(const std::optional<T>& x) {
  return x ? Value(*x) : Value(nullptr);
}

template <class T> Value opt_golden(const std::optional<T>& x) {
  return x ? golden(*x) : Value(nullptr);
}

Value strings_golden(const std::vector<std::string>& strings);

Value opt_strings(const std::optional<std::vector<std::string>>& x) {
  return x ? strings_golden(*x) : Value(nullptr);
}

template <class T, class F> Value opt_with(const std::optional<T>& x, F&& to_golden) {
  return x ? std::forward<F>(to_golden)(*x) : Value(nullptr);
}

Value variant(std::string name, Value payload) {
  return Value::object({{std::move(name), std::move(payload)}});
}

Value timing_golden(FilterTiming timing) {
  return timing == FilterTiming::AfterExtract ? "after_extract" : "before_extract";
}

Value traits_golden(const TraitPredicate& predicate) {
  Json json;
  to_json(json, predicate);
  Value value = json;
  return value;
}

Value strings_golden(const std::vector<std::string>& strings) {
  Value array = Value::array();
  for (const std::string& s : strings) {
    array.push_back(s);
  }
  return array;
}

// A map as an object, each value as its golden (a string as itself).
template <class Map> Value map_golden(const Map& map) {
  Value object = Value::object();
  for (const auto& [key, item] : map) {
    if constexpr (std::is_same_v<std::decay_t<decltype(item)>, std::string>) {
      object[key] = item;
    } else {
      object[key] = golden(item);
    }
  }
  return object;
}

} // namespace

Value golden_toml(const Json& json) {
  if (json.is_object()) {
    Value object = Value::object();
    for (const auto& [key, member] : json.items()) {
      object[key] = golden_toml(member);
    }
    return object;
  }
  if (json.is_array()) {
    Value array = Value::array();
    for (const Json& element : json) {
      array.push_back(golden_toml(element));
    }
    return array;
  }
  if (json.is_number_float()) {
    return golden_f64(json.get<double>());
  }
  if (json.is_number_integer()) {
    return json.get<std::int64_t>();
  }
  if (json.is_boolean()) {
    return json.get<bool>();
  }
  return json.get<std::string>();
}

Value golden(const FallbackSpec& spec) {
  if (const auto* single = std::get_if<FallbackSpec::Single>(&spec.value)) {
    return variant("Single", single->_0);
  }
  return variant("Multiple", strings_golden(std::get<FallbackSpec::Multiple>(spec.value)._0));
}

Value golden(const ModelSpec& spec) {
  if (const auto* fixed = std::get_if<ModelSpec::Fixed>(&spec.value)) {
    return variant("Fixed", fixed->_0);
  }
  if (const auto* round_robin = std::get_if<ModelSpec::RoundRobin>(&spec.value)) {
    return variant("RoundRobin", Value::object({{"models", strings_golden(round_robin->models)}}));
  }
  Value entries = Value::array();
  for (const auto& [id, weight] : std::get<ModelSpec::Weighted>(spec.value)._0) {
    entries.push_back(Value::array({id, golden_f64(weight)}));
  }
  return variant("Weighted", std::move(entries));
}

Value golden(const PromptSpec& spec) {
  if (const auto* plain = std::get_if<PromptSpec::Plain>(&spec.value)) {
    return variant("Plain", plain->_0);
  }
  if (const auto* indexed = std::get_if<PromptSpec::Indexed>(&spec.value)) {
    return variant("Indexed", strings_golden(indexed->_0));
  }
  return variant("Keyed", map_golden(std::get<PromptSpec::Keyed>(spec.value)._0));
}

Value golden(const DisplayOverride& spec) {
  if (const auto* flag = std::get_if<DisplayOverride::Bool>(&spec.value)) {
    return variant("Bool", flag->_0);
  }
  if (const auto* fixed = std::get_if<DisplayOverride::Fixed>(&spec.value)) {
    return variant("Fixed", fixed->_0);
  }
  if (const auto* random = std::get_if<DisplayOverride::Random>(&spec.value)) {
    return variant("Random", strings_golden(random->_0));
  }
  return variant("Map", map_golden(std::get<DisplayOverride::Map>(spec.value)._0));
}

Value golden(const OutputFilterTrigger& trigger) {
  return Value::object({
      {"random", opt_f64(trigger.random)},
      {"models", opt_strings(trigger.models)},
      {"traits", opt_with(trigger.traits, traits_golden)},
  });
}

Value golden(FilterTiming timing) { return timing_golden(timing); }

Value golden(const Sampling& sampling) {
  return Value::object({
      {"top_p", opt_f32(sampling.top_p)},
      {"frequency_penalty", opt_f32(sampling.frequency_penalty)},
      {"presence_penalty", opt_f32(sampling.presence_penalty)},
      {"repetition_penalty", opt_f32(sampling.repetition_penalty)},
  });
}

Value golden(const TierConfig& tier) {
  return Value::object({
      {"model", opt_golden(tier.model)},
      {"fallback", opt_golden(tier.fallback)},
      {"allow_traits", opt_strings(tier.allow_traits)},
      {"output_filter", opt_plain(tier.output_filter)},
      {"filter_prompt", opt_golden(tier.filter_prompt)},
      {"trigger", opt_golden(tier.trigger)},
      {"timing", opt_with(tier.timing, timing_golden)},
      {"retry_depth", opt_plain(tier.retry_depth)},
      {"model_preset", opt_plain(tier.model_preset)},
  });
}

Value golden(const ModelPreset& preset) {
  return Value::object({
      {"model", golden(preset.model)},
      {"fallback", opt_golden(preset.fallback)},
  });
}

Value golden(const DefaultConfig& defaults) {
  return Value::object({
      {"fallback_model", opt_plain(defaults.fallback_model)},
      {"fallback_temperature", opt_f64(defaults.fallback_temperature)},
      {"fallback_max_tokens", opt_plain(defaults.fallback_max_tokens)},
      {"ignore_providers", strings_golden(defaults.ignore_providers)},
      {"provider_sort", opt_plain(defaults.provider_sort)},
  });
}

Value golden(const BodyRule& rule) {
  Value params = Value::object();
  for (const auto& [key, value] : rule.params) {
    params[key] = value;
  }
  return Value::object({
      {"tasks", opt_strings(rule.tasks)},
      {"params", std::move(params)},
  });
}

Value golden(const ProviderEntry& entry) {
  Value body = Value(nullptr);
  if (entry.body) {
    body = Value::array();
    for (const BodyRule& rule : *entry.body) {
      body.push_back(golden(rule));
    }
  }
  Value headers = nullptr;
  if (entry.headers) {
    headers = map_golden(*entry.headers);
  }
  return Value::object({
      {"chat", opt_plain(entry.chat)},
      {"embeddings", opt_plain(entry.embeddings)},
      {"headers", std::move(headers)},
      {"body", std::move(body)},
  });
}

Value golden(const InputFilterTrigger& trigger) { return golden_f64(trigger._0); }

Value golden(const Tones& tones) {
  return Value::object({
      {"emotional", golden_f64(tones.emotional)},
      {"focused", golden_f64(tones.focused)},
      {"erotic", golden_f64(tones.erotic)},
      {"mean", golden_f64(tones.mean)},
      {"drowsy", golden_f64(tones.drowsy)},
  });
}

Value golden(const TaskConfig& task) {
  Value output_regex = Value::array();
  for (const OutputRegexRule& rule : task.output_regex) {
    output_regex.push_back(Value::object({
        {"models", strings_golden(rule.models)},
        {"pattern", rule.pattern},
        {"replacement", opt_plain(rule.replacement)},
    }));
  }
  return Value::object({
      {"model", golden(task.model)},
      {"model_read", opt_plain(task.model_read)},
      {"model_write", opt_plain(task.model_write)},
      {"temperature", opt_f64(task.temperature)},
      {"top_p", opt_f32(task.top_p)},
      {"frequency_penalty", opt_f32(task.frequency_penalty)},
      {"presence_penalty", opt_f32(task.presence_penalty)},
      {"repetition_penalty", opt_f32(task.repetition_penalty)},
      {"max_tokens", opt_plain(task.max_tokens)},
      {"description", task.description},
      {"fallback", opt_golden(task.fallback)},
      {"model_preset", opt_plain(task.model_preset)},
      {"allow_traits", opt_strings(task.allow_traits)},
      {"reasoning", opt_with(task.reasoning, golden_toml)},
      {"probability", opt_f64(task.probability)},
      {"model_name_display_override", opt_golden(task.model_name_display_override)},
      {"output_filter", opt_plain(task.output_filter)},
      {"input_filter", opt_golden(task.input_filter)},
      {"output_regex", std::move(output_regex)},
      {"filter_prompt", opt_golden(task.filter_prompt)},
      {"trigger", opt_golden(task.trigger)},
      {"timing", opt_with(task.timing, timing_golden)},
      {"retry_depth", opt_plain(task.retry_depth)},
      {"ghosting", opt_plain(task.ghosting)},
      {"timeout_secs", opt_plain(task.timeout_secs)},
      {"structured_output", opt_plain(task.structured_output)},
      {"tiers", map_golden(task.tiers)},
      {"tts_audio_tags", opt_plain(task.tts_audio_tags)},
      {"recall", opt_plain(task.recall)},
      {"interval_hours", opt_plain(task.interval_hours)},
      {"retention_days", opt_plain(task.retention_days)},
      {"round_secs", opt_plain(task.round_secs)},
      {"debounce_secs", opt_plain(task.debounce_secs)},
      {"thread_cooldown_secs", opt_plain(task.thread_cooldown_secs)},
      {"daily_cap", opt_plain(task.daily_cap)},
      {"reply_window_secs", opt_plain(task.reply_window_secs)},
      {"active_window_hours", opt_plain(task.active_window_hours)},
      {"context_days", opt_plain(task.context_days)},
      {"tones", opt_golden(task.tones)},
  });
}

Value golden(const ModelConfig& config) {
  return Value::object({
      {"defaults", golden(config.defaults)},
      {"providers", map_golden(config.providers)},
      {"model_presets", map_golden(config.model_presets)},
      {"tasks", map_golden(config.tasks)},
  });
}

Value golden(const ResolvedModel& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"sampling", golden(resolved.sampling)},
      {"max_tokens", resolved.max_tokens},
      {"allow_traits", opt_strings(resolved.allow_traits)},
      {"retry_depth", resolved.retry_depth},
  });
}

Value golden(const ResolvedOutputFilter& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"filter_prompt", resolved.filter_prompt},
      {"trigger", golden(resolved.trigger)},
      {"timing", timing_golden(resolved.timing)},
      {"retry_depth", resolved.retry_depth},
      {"sampling", golden(resolved.sampling)},
  });
}

Value golden(const ResolvedInputFilter& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"filter_prompt", resolved.filter_prompt},
      {"retry_depth", resolved.retry_depth},
      {"probability", golden_f64(resolved.probability)},
      {"sampling", golden(resolved.sampling)},
  });
}

Value golden(const ResolvedVision& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"describe_prompt", resolved.describe_prompt},
      {"retry_depth", resolved.retry_depth},
      {"sampling", golden(resolved.sampling)},
  });
}

Value golden(const ResolvedVoice& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"directive", resolved.directive},
      {"recall", resolved.recall},
      {"sampling", golden(resolved.sampling)},
  });
}

Value golden(const ResolvedSpeech& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"sampling", golden(resolved.sampling)},
      {"base", resolved.base},
  });
}

Value golden(const ResolvedVideoPromptCompose& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"prompt", resolved.prompt},
      {"timeout", golden_duration(resolved.timeout)},
      {"sampling", golden(resolved.sampling)},
  });
}

Value golden(const ResolvedImagePromptCompose& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"compose_prompt", resolved.compose_prompt},
      {"retry_depth", resolved.retry_depth},
      {"variant_key", opt_plain(resolved.variant_key)},
      {"sampling", golden(resolved.sampling)},
  });
}

Value golden(const ResolvedPde& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"decision_prompt", resolved.decision_prompt},
      {"retry_depth", resolved.retry_depth},
      {"structured_output", resolved.structured_output},
      {"sampling", golden(resolved.sampling)},
      {"timeout", golden_duration(resolved.timeout)},
  });
}

Value golden(const ResolvedGroupDirector& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"director_prompt", resolved.director_prompt},
      {"structured_output", resolved.structured_output},
      {"sampling", golden(resolved.sampling)},
  });
}

Value golden(const ResolvedProductQa& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"answer_prompt", resolved.answer_prompt},
      {"retry_depth", resolved.retry_depth},
      {"sampling", golden(resolved.sampling)},
  });
}

Value golden(const ResolvedWardrobe& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"steward_prompt", resolved.steward_prompt},
      {"retry_depth", resolved.retry_depth},
      {"sampling", golden(resolved.sampling)},
  });
}

Value golden(const ResolvedReaction& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"prompt", resolved.prompt},
      {"probability", golden_f64(resolved.probability)},
      {"sampling", golden(resolved.sampling)},
  });
}

Value golden(const ResolvedScene& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"prompt", resolved.prompt},
      {"retry_depth", resolved.retry_depth},
      {"sampling", golden(resolved.sampling)},
  });
}

Value golden(const ResolvedExtract& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"extract_prompt", resolved.extract_prompt},
      {"retry_depth", resolved.retry_depth},
      {"sampling", golden(resolved.sampling)},
  });
}

Value golden(const ResolvedWorldDirector& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"director_prompt", resolved.director_prompt},
      {"retry_depth", resolved.retry_depth},
      {"structured_output", resolved.structured_output},
      {"interval_hours", resolved.interval_hours},
      {"retention_days", resolved.retention_days},
      {"sampling", golden(resolved.sampling)},
  });
}

Value golden(const ResolvedWorldComment& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"comment_prompt", resolved.comment_prompt},
      {"retry_depth", resolved.retry_depth},
      {"structured_output", resolved.structured_output},
      {"round_secs", resolved.round_secs},
      {"sampling", golden(resolved.sampling)},
  });
}

Value golden(const ResolvedWorldReply& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"reply_prompt", resolved.reply_prompt},
      {"retry_depth", resolved.retry_depth},
      {"debounce_secs", resolved.debounce_secs},
      {"thread_cooldown_secs", resolved.thread_cooldown_secs},
      {"daily_cap", resolved.daily_cap},
      {"reply_window_secs", resolved.reply_window_secs},
      {"sampling", golden(resolved.sampling)},
  });
}

Value golden(const ResolvedWorldStories& resolved) {
  return Value::object({
      {"model", resolved.model},
      {"fallback_model", strings_golden(resolved.fallback_model)},
      {"temperature", golden_f64(resolved.temperature)},
      {"max_tokens", resolved.max_tokens},
      {"director_prompt", resolved.director_prompt},
      {"retry_depth", resolved.retry_depth},
      {"structured_output", resolved.structured_output},
      {"interval_hours", resolved.interval_hours},
      {"retention_days", resolved.retention_days},
      {"active_window_hours", resolved.active_window_hours},
      {"context_days", resolved.context_days},
      {"sampling", golden(resolved.sampling)},
  });
}

Value golden(const EmbedTarget& target) {
  Value route;
  if (std::holds_alternative<EmbedRoute::Voyage>(target.route.value)) {
    route = "Voyage";
  } else if (std::holds_alternative<EmbedRoute::OpenRouter>(target.route.value)) {
    route = "OpenRouter";
  } else {
    route = variant("Custom", std::get<EmbedRoute::Custom>(target.route.value)._0);
  }
  return Value::object({{"model", target.model}, {"route", std::move(route)}});
}

Value golden(const ResolvedEmbedding& resolved) {
  return Value::object({{"read", golden(resolved.read)}, {"write", golden(resolved.write)}});
}

} // namespace eros::llm::testing
