// SPDX-License-Identifier: MIT
// `model_config.*` resolution: the resolved model of a task and tier, the display override, and the
// output, input and tone settings. The shapes are described in
// `tools/llm-golden/src/ops/model_config_resolve.rs`.

#include "eros/llm/model_config.hpp"

#include "support/golden_json.hpp"
#include "support/golden_model_config.hpp"
#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::testing {

namespace {

using core::Value;
using namespace model_config;

// The config the input names, which has to load: `toml`, `file` or `dir`.
ModelConfig config_of(const Value& input) {
  const auto path_at = [&input](const char* name) {
    return std::filesystem::path{input.at(name).get_ref<const std::string&>()};
  };
  std::optional<std::expected<ModelConfig, LlmError>> loaded;
  if (input.contains("toml")) {
    loaded = ModelConfig::from_toml_str(input.at("toml").get_ref<const std::string&>());
  } else if (input.contains("file")) {
    loaded = ModelConfig::from_toml_file(path_at("file"));
  } else if (input.contains("dir")) {
    loaded = ModelConfig::from_toml_dir(path_at("dir"));
  } else {
    throw std::invalid_argument("the input takes `toml`, `file` or `dir`");
  }
  if (!*loaded) {
    throw std::invalid_argument("the config does not load: " + to_string(loaded->error()));
  }
  return std::move(**loaded);
}

// `[task, tier | null]`: the tier is a view into `pair`.
std::optional<std::string_view> tier_of(const Value& tier) {
  return tier.is_string() ? std::optional<std::string_view>{tier.get_ref<const std::string&>()}
                          : std::nullopt;
}

const std::string& task_of(const Value& pair) { return pair.at(0).get_ref<const std::string&>(); }

OpTable model_config_resolve_ops() {
  OpTable ops;
  ops["model_config.ModelConfig::resolve"] = [](const Value& input, CaseContext&) {
    ModelConfig config = config_of(input);
    const std::uint64_t expand = input.value("expand", std::uint64_t{0});
    for (std::uint64_t i = 0; i < expand; ++i) {
      if (const auto expanded = config.expand_presets(); !expanded) {
        throw std::invalid_argument("expanding again fails: " + expanded.error());
      }
    }
    Value resolved = Value::array();
    const std::uint64_t times = input.value("times", std::uint64_t{1});
    for (std::uint64_t i = 0; i < times; ++i) {
      for (const Value& call : input.at("calls")) {
        resolved.push_back(golden(config.resolve(task_of(call), tier_of(call.at(1)))));
      }
    }
    Value answer = Value::object({{"resolved", std::move(resolved)}});
    if (input.value("config", false)) {
      answer["config"] = golden(config);
    }
    return ok(std::move(answer));
  };
  ops["model_config.ModelConfig::display_override"] = [](const Value& input, CaseContext&) {
    const ModelConfig config = config_of(input);
    std::optional<std::string> actual;
    if (input.contains("actual")) {
      actual = input.at("actual").get<std::string>();
    }
    Value shown = Value::array();
    for (const Value& task : input.at("tasks")) {
      const auto found = config.display_override(task.get_ref<const std::string&>());
      Value text = nullptr;
      if (found && actual) {
        if (const auto displayed = found->display(*actual)) {
          text = *displayed;
        }
      }
      shown.push_back(Value::object({
          {"override", found ? golden(*found) : Value(nullptr)},
          {"shown", std::move(text)},
      }));
    }
    return ok(std::move(shown));
  };
  ops["model_config.ModelConfig::output_filter_enabled"] = [](const Value& input, CaseContext&) {
    const ModelConfig config = config_of(input);
    Value enabled = Value::array();
    for (const Value& probe : input.at("probes")) {
      enabled.push_back(config.output_filter_enabled(task_of(probe), tier_of(probe.at(1))));
    }
    return ok(std::move(enabled));
  };
  ops["model_config.ModelConfig::resolve_output_filter"] = [](const Value& input, CaseContext&) {
    const ModelConfig config = config_of(input);
    Value filters = Value::array();
    for (const Value& tier : input.at("tiers")) {
      const auto filter = config.resolve_output_filter(tier_of(tier));
      filters.push_back(filter ? golden(*filter) : Value(nullptr));
    }
    return ok(std::move(filters));
  };
  ops["model_config.ModelConfig::input_filter_probability"] = [](const Value& input, CaseContext&) {
    const ModelConfig config = config_of(input);
    return ok(Value::object({
        {"input_filter_probability", golden_f64(config.input_filter_probability())},
        {"input_filter_enabled", config.input_filter_enabled()},
        {"tone_emotional_probability", golden_f64(config.tone_emotional_probability())},
        {"tone_focused_probability", golden_f64(config.tone_focused_probability())},
        {"tone_erotic_probability", golden_f64(config.tone_erotic_probability())},
        {"tone_mean_probability", golden_f64(config.tone_mean_probability())},
        {"tone_drowsy_probability", golden_f64(config.tone_drowsy_probability())},
    }));
  };
  ops["model_config.ModelConfig::resolve_input_filter"] = [](const Value& input, CaseContext&) {
    const ModelConfig config = config_of(input);
    const auto filter = config.resolve_input_filter();
    return ok(filter ? golden(*filter) : Value(nullptr));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::model_config_resolve") {
  run_area("model_config_resolve", model_config_resolve_ops());
}

} // namespace eros::llm::testing
