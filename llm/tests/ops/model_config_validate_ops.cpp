// SPDX-License-Identifier: MIT
// `model_config.*` boot gates of the prompt, tier, sampling and tone settings. The shapes are
// described in `tools/llm-golden/src/ops/model_config_validate.rs`.

#include "eros/llm/model_config.hpp"

#include "support/case_config.hpp"
#include "support/golden_json.hpp"
#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <expected>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace eros::llm::testing {

namespace {

using core::Value;
using namespace model_config;

// `{"Ok": null}` or `{"Err": text}`.
Value verdict(const std::expected<void, std::string>& result) {
  return result ? Value::object({{"Ok", nullptr}}) : Value::object({{"Err", result.error()}});
}

// The methods the `ModelConfig::` ops and `calls` run.
constexpr std::array<std::string_view, 7> METHODS = {
    "validate_extraction_prompts",
    "validate_prompt_variants",
    "validate_affinity_prompt_unset",
    "validate_structuring_prompt_unset",
    "validate_tier_blocks",
    "validate_sampling",
    "validate_tones",
};

// What `method` returns on `config`, in golden form.
Value call_method(const ModelConfig& config, std::string_view method) {
  if (method == "validate_extraction_prompts") {
    return verdict(config.validate_extraction_prompts());
  }
  if (method == "validate_prompt_variants") {
    return verdict(config.validate_prompt_variants());
  }
  if (method == "validate_affinity_prompt_unset") {
    return verdict(config.validate_affinity_prompt_unset());
  }
  if (method == "validate_structuring_prompt_unset") {
    return verdict(config.validate_structuring_prompt_unset());
  }
  if (method == "validate_tier_blocks") {
    return verdict(config.validate_tier_blocks());
  }
  if (method == "validate_sampling") {
    return verdict(config.validate_sampling());
  }
  if (method == "validate_tones") {
    return verdict(config.validate_tones());
  }
  throw std::invalid_argument("no method " + std::string{method});
}

OpTable model_config_validate_ops() {
  OpTable ops;
  for (const std::string_view method : METHODS) {
    ops["model_config.ModelConfig::" + std::string{method}] = [method](const Value& input,
                                                                       CaseContext&) {
      const ModelConfig config = config_of(input);
      if (!input.contains("calls")) {
        return ok(call_method(config, method));
      }
      Value answers = Value::array();
      for (const Value& call : input.at("calls")) {
        answers.push_back(call_method(config, call.get_ref<const std::string&>()));
      }
      return ok(std::move(answers));
    };
  }
  return ops;
}

} // namespace

TEST_CASE("golden::model_config_validate") {
  run_area("model_config_validate", model_config_validate_ops());
}

} // namespace eros::llm::testing
