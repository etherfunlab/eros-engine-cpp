// SPDX-License-Identifier: MIT
// `model_config.*` per-task resolvers, second half. The shapes are described in
// `tools/llm-golden/src/ops/model_config_tasks_b.rs`.

#include "eros/llm/model_config.hpp"

#include "support/case_config.hpp"
#include "support/golden_json.hpp"
#include "support/golden_model_config.hpp"
#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace eros::llm::testing {

namespace {

using core::Value;
using namespace model_config;

// `null` for none, else the golden form of the struct.
template <class T> Value golden_or_null(const std::optional<T>& resolved) {
  return resolved ? golden(*resolved) : Value(nullptr);
}

// The methods the `ModelConfig::` ops and `calls` run.
constexpr std::array<std::string_view, 16> METHODS = {
    "resolve_image_prompt_compose", "resolve_image_edit_compose",
    "pde_ghosting_enabled",         "resolve_embedding",
    "resolve_insight_extract",      "resolve_dreaming_scan",
    "resolve_arc_rewrite",          "resolve_character_insight_extract",
    "resolve_user_insight_extract", "resolve_structuring",
    "resolve_profile_rebuild",      "resolve_activity_judge",
    "resolve_world_director",       "resolve_world_comment",
    "resolve_world_reply",          "resolve_world_stories_director",
};

// The `variant` of `args`: text, or none for `null` or absent.
std::optional<std::string_view> variant_of(const Value& args) {
  if (args.contains("variant") && args.at("variant").is_string()) {
    return args.at("variant").get_ref<const std::string&>();
  }
  return std::nullopt;
}

// What `method` returns on `config`, in golden form; `args` holds `variant`, `stage2` and
// `stage1`.
Value call_method(const ModelConfig& config, std::string_view method, const Value& args) {
  if (method == "resolve_image_prompt_compose") {
    return golden_or_null(config.resolve_image_prompt_compose(variant_of(args)));
  }
  if (method == "resolve_image_edit_compose") {
    return golden_or_null(config.resolve_image_edit_compose(variant_of(args)));
  }
  if (method == "pde_ghosting_enabled") {
    return config.pde_ghosting_enabled();
  }
  if (method == "resolve_embedding") {
    return golden(config.resolve_embedding());
  }
  if (method == "resolve_insight_extract") {
    return golden_or_null(config.resolve_insight_extract());
  }
  if (method == "resolve_dreaming_scan") {
    return golden_or_null(config.resolve_dreaming_scan());
  }
  if (method == "resolve_arc_rewrite") {
    return golden_or_null(config.resolve_arc_rewrite());
  }
  if (method == "resolve_character_insight_extract") {
    return golden_or_null(config.resolve_character_insight_extract());
  }
  if (method == "resolve_user_insight_extract") {
    return golden_or_null(config.resolve_user_insight_extract());
  }
  if (method == "resolve_structuring") {
    return golden(config.resolve_structuring(args.at("stage2").get_ref<const std::string&>(),
                                             args.at("stage1").get_ref<const std::string&>()));
  }
  if (method == "resolve_profile_rebuild") {
    return golden(config.resolve_profile_rebuild());
  }
  if (method == "resolve_activity_judge") {
    return golden(config.resolve_activity_judge());
  }
  if (method == "resolve_world_director") {
    return golden_or_null(config.resolve_world_director());
  }
  if (method == "resolve_world_comment") {
    return golden_or_null(config.resolve_world_comment());
  }
  if (method == "resolve_world_reply") {
    return golden_or_null(config.resolve_world_reply());
  }
  if (method == "resolve_world_stories_director") {
    return golden_or_null(config.resolve_world_stories_director());
  }
  throw std::invalid_argument("no method " + std::string{method});
}

OpTable model_config_tasks_b_ops() {
  OpTable ops;
  for (const std::string_view method : METHODS) {
    ops["model_config.ModelConfig::" + std::string{method}] = [method](const Value& input,
                                                                       CaseContext&) {
      const ModelConfig config = config_of(input);
      if (!input.contains("calls")) {
        return ok(call_method(config, method, input));
      }
      Value answers = Value::array();
      for (const Value& call : input.at("calls")) {
        if (call.is_string()) {
          answers.push_back(call_method(config, call.get_ref<const std::string&>(), Value{}));
        } else {
          answers.push_back(
              call_method(config, call.at("method").get_ref<const std::string&>(), call));
        }
      }
      return ok(std::move(answers));
    };
  }
  return ops;
}

} // namespace

TEST_CASE("golden::model_config_tasks_b") {
  run_area("model_config_tasks_b", model_config_tasks_b_ops());
}

} // namespace eros::llm::testing
