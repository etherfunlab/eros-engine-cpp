// SPDX-License-Identifier: MIT
#include "eros/llm/model_config.hpp"

#include "model_config_internal.hpp"
#include "serde_json_reader.hpp"
#include "toml_bridge.hpp"

#include "eros/core/json.hpp"
#include "eros/llm/error.hpp"

#include <algorithm>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::model_config {

namespace {

// Rust's `{:?}` of a list of strings: `["a", "b"]`.
std::string debug_names(const std::vector<std::string>& names) {
  std::string text = "[";
  for (const std::string& name : names) {
    if (text.size() > 1) {
      text += ", ";
    }
    text += detail::debug_str(name);
  }
  return text + "]";
}

// What a block that names a preset gets: a copy of the preset's `model`, counting on its own, and
// its `fallback`.
struct Expansion {
  ModelSpec model;
  std::optional<FallbackSpec> fallback;
};

// The expansion of `block`, which names `name`; `own` says that the block writes `model` or
// `fallback` itself, which a preset does not combine with.
std::expected<Expansion, std::string>
lookup(const std::unordered_map<std::string, ModelPreset>& presets,
       const std::vector<std::string>& preset_names, const std::string& block,
       const std::string& name, bool own) {
  if (own) {
    return std::unexpected{block + ": model_preset `" + name +
                           "` cannot be combined with the block's own `model` or `fallback` — a "
                           "block either names a preset or writes its own"};
  }
  const auto found = presets.find(name);
  if (found == presets.end()) {
    return std::unexpected{
        block + ": model_preset `" + name +
        "` is not defined in [model_presets] (defined: " + debug_names(preset_names) + ")"};
  }
  return Expansion{
      .model = detail::with_own_cursor(found->second.model),
      .fallback = found->second.fallback,
  };
}

// An empty `model` is the same as an absent one, as in `resolve`.
bool writes_model(const ModelSpec& model) { return !detail::candidate_ids(model).empty(); }

std::vector<std::string> sorted_keys(const auto& map) {
  std::vector<std::string> names;
  names.reserve(map.size());
  for (const auto& entry : map) {
    names.push_back(entry.first);
  }
  std::ranges::sort(names);
  return names;
}

} // namespace

std::expected<ModelConfig, LlmError> ModelConfig::from_toml_str(std::string_view text) {
  const std::expected<core::Json, std::string> document = detail::parse_toml(text);
  if (!document) {
    return std::unexpected{LlmError{LlmError::TomlDecode{document.error()}}};
  }
  ModelConfig config;
  try {
    config = document->get<ModelConfig>();
  } catch (const core::Json::exception& e) {
    return std::unexpected{LlmError{LlmError::TomlDecode{std::string{e.what()} + "\n"}}};
  }
  if (auto expanded = config.expand_presets(); !expanded) {
    return std::unexpected{LlmError{LlmError::Config{std::move(expanded.error())}}};
  }
  return config;
}

std::expected<void, std::string> ModelConfig::expand_presets() {
  const std::vector<std::string> preset_names = sorted_keys(model_presets);
  for (const std::string& name : preset_names) {
    if (detail::candidate_ids(model_presets.at(name).model).empty()) {
      return std::unexpected{"[model_presets." + name + "]: `model` must name at least one model"};
    }
  }
  if (const auto embedding = tasks.find("embedding");
      embedding != tasks.end() && embedding->second.model_preset) {
    return std::unexpected{"[tasks.embedding]: model_preset `" + *embedding->second.model_preset +
                           "` is not supported — the embedding model is a read/write pair and "
                           "takes no fallback"};
  }

  // Sorted walk, so that the first error is the same on every boot.
  for (const std::string& name : sorted_keys(tasks)) {
    TaskConfig& task = tasks.at(name);
    if (task.model_preset) {
      const bool own = writes_model(task.model) || task.fallback.has_value();
      auto expansion =
          lookup(model_presets, preset_names, "[tasks." + name + "]", *task.model_preset, own);
      if (!expansion) {
        return std::unexpected{std::move(expansion.error())};
      }
      task.model = std::move(expansion->model);
      task.fallback = std::move(expansion->fallback);
      task.model_preset.reset();
    }
    for (const std::string& tier_name : sorted_keys(task.tiers)) {
      TierConfig& tier = task.tiers.at(tier_name);
      if (!tier.model_preset) {
        continue;
      }
      const bool own = (tier.model && writes_model(*tier.model)) || tier.fallback.has_value();
      std::string block = "[tasks.";
      block += name;
      block += ".tiers.";
      block += tier_name;
      block += ']';
      auto expansion = lookup(model_presets, preset_names, block, *tier.model_preset, own);
      if (!expansion) {
        return std::unexpected{std::move(expansion.error())};
      }
      tier.model = std::move(expansion->model);
      tier.fallback = std::move(expansion->fallback);
      tier.model_preset.reset();
    }
  }
  return {};
}

} // namespace eros::llm::model_config
