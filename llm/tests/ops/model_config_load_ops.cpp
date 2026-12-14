// SPDX-License-Identifier: MIT
// `model_config.*` loaders: where the config comes from and how it is read from disk. The shapes
// are described in `tools/llm-golden/src/ops/model_config_load.rs`.

#include "eros/llm/model_config.hpp"

#include "support/golden_json.hpp"
#include "support/golden_model_config.hpp"
#include "support/golden_runner.hpp"
#include "support/llm_error_recipe.hpp"

#include <catch2/catch_test_macros.hpp>

#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace eros::llm::testing {

namespace {

using core::Value;
using namespace model_config;

std::optional<std::string> optional_text(const Value& input, const char* name) {
  const Value& value = input.at(name);
  return value.is_string() ? std::optional<std::string>{value.get<std::string>()} : std::nullopt;
}

OpResult config_outcome(const std::expected<ModelConfig, LlmError>& config) {
  if (!config) {
    return llm_error_outcome(config.error());
  }
  return ok(golden(*config));
}

OpTable model_config_load_ops() {
  OpTable ops;
  ops["model_config.resolve_config_source"] = [](const Value& input, CaseContext&) {
    const auto source =
        resolve_config_source(optional_text(input, "path"), optional_text(input, "dir"));
    if (!source) {
      return llm_error_outcome(source.error());
    }
    if (const auto* file = std::get_if<ConfigSource::File>(&source->value)) {
      return ok(Value::object({{"File", file->_0}}));
    }
    return ok(Value::object({{"Dir", std::get<ConfigSource::Dir>(source->value)._0}}));
  };
  ops["model_config.ModelConfig::from_toml_file"] = [](const Value& input, CaseContext&) {
    return config_outcome(
        ModelConfig::from_toml_file(std::filesystem::path{input.get_ref<const std::string&>()}));
  };
  ops["model_config.ModelConfig::from_toml_dir"] = [](const Value& input, CaseContext&) {
    return config_outcome(
        ModelConfig::from_toml_dir(std::filesystem::path{input.get_ref<const std::string&>()}));
  };
  ops["model_config.ModelConfig::load"] = [](const Value&, CaseContext&) {
    const auto config = ModelConfig::load();
    if (!config) {
      return llm_error_outcome(config.error());
    }
    return ok(golden(**config));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::model_config_load") { run_area("model_config_load", model_config_load_ops()); }

} // namespace eros::llm::testing
