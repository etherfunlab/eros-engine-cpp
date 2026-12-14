// SPDX-License-Identifier: MIT
// `model_config.*` per-task resolvers, first half, and the resolved structs of their range. The
// shapes are described in `tools/llm-golden/src/ops/model_config_tasks_a.rs`.

#include "eros/llm/model_config.hpp"

#include "support/case_config.hpp"
#include "support/golden_json.hpp"
#include "support/golden_model_config.hpp"
#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <expected>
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

// `null` for none, else the golden form of the struct.
template <class T> Value golden_or_null(const std::optional<T>& resolved) {
  return resolved ? golden(*resolved) : Value(nullptr);
}

// `{"Ok": null}` or `{"Err": text}`.
Value verdict(const std::expected<void, std::string>& result) {
  return result ? Value::object({{"Ok", nullptr}}) : Value::object({{"Err", result.error()}});
}

// The methods without arguments that the `ModelConfig::` ops and `calls` run.
constexpr std::array<std::string_view, 26> METHODS = {
    "resolve_vision",
    "resolve_voice",
    "validate_voice_model",
    "resolve_speech",
    "validate_speech_model",
    "resolve_pde",
    "resolve_group_director",
    "validate_group_director_prompt",
    "validate_pde_timeout",
    "resolve_product_qa",
    "product_qa_enabled",
    "pde_enabled",
    "wardrobe_prompt_set",
    "wardrobe_enabled",
    "resolve_wardrobe",
    "reaction_enabled",
    "resolve_reaction",
    "resolve_video_prompt_compose",
    "video_prompt_compose_budget",
    "validate_video_prompt_compose",
    "validate_reaction",
    "scene_director_enabled",
    "scene_secretary_enabled",
    "resolve_scene_director",
    "resolve_scene_secretary",
    "validate_product_qa_prompt",
};

// What `method` returns on `config`, in golden form.
Value call_method(const ModelConfig& config, std::string_view method) {
  if (method == "resolve_vision") {
    return golden_or_null(config.resolve_vision());
  }
  if (method == "resolve_voice") {
    return golden_or_null(config.resolve_voice());
  }
  if (method == "validate_voice_model") {
    return verdict(config.validate_voice_model());
  }
  if (method == "resolve_speech") {
    return golden_or_null(config.resolve_speech());
  }
  if (method == "validate_speech_model") {
    return verdict(config.validate_speech_model());
  }
  if (method == "resolve_pde") {
    return golden_or_null(config.resolve_pde());
  }
  if (method == "resolve_group_director") {
    return golden_or_null(config.resolve_group_director());
  }
  if (method == "validate_group_director_prompt") {
    return verdict(config.validate_group_director_prompt());
  }
  if (method == "validate_pde_timeout") {
    return verdict(config.validate_pde_timeout());
  }
  if (method == "resolve_product_qa") {
    return golden_or_null(config.resolve_product_qa());
  }
  if (method == "product_qa_enabled") {
    return config.product_qa_enabled();
  }
  if (method == "pde_enabled") {
    return config.pde_enabled();
  }
  if (method == "wardrobe_prompt_set") {
    return config.wardrobe_prompt_set();
  }
  if (method == "wardrobe_enabled") {
    return config.wardrobe_enabled();
  }
  if (method == "resolve_wardrobe") {
    return golden_or_null(config.resolve_wardrobe());
  }
  if (method == "reaction_enabled") {
    return config.reaction_enabled();
  }
  if (method == "resolve_reaction") {
    return golden_or_null(config.resolve_reaction());
  }
  if (method == "resolve_video_prompt_compose") {
    return golden_or_null(config.resolve_video_prompt_compose());
  }
  if (method == "video_prompt_compose_budget") {
    const auto budget = config.video_prompt_compose_budget();
    return budget ? golden_duration(*budget) : Value(nullptr);
  }
  if (method == "validate_video_prompt_compose") {
    return verdict(config.validate_video_prompt_compose());
  }
  if (method == "validate_reaction") {
    return verdict(config.validate_reaction());
  }
  if (method == "scene_director_enabled") {
    return config.scene_director_enabled();
  }
  if (method == "scene_secretary_enabled") {
    return config.scene_secretary_enabled();
  }
  if (method == "resolve_scene_director") {
    return golden_or_null(config.resolve_scene_director());
  }
  if (method == "resolve_scene_secretary") {
    return golden_or_null(config.resolve_scene_secretary());
  }
  if (method == "validate_product_qa_prompt") {
    return verdict(config.validate_product_qa_prompt());
  }
  throw std::invalid_argument("no method " + std::string{method});
}

// The ops that build a resolved struct from the fields of its golden form and answer its golden
// form.
void add_struct_ops(OpTable& ops) {
  ops["model_config.ResolvedVoice"] = [](const Value& input, CaseContext&) {
    return ok(golden(ResolvedVoice{
        .model = str_of(input, "model"),
        .fallback_model = strings_of(input.at("fallback_model")),
        .temperature = f64_of(input, "temperature"),
        .max_tokens = u32_of(input, "max_tokens"),
        .directive = str_of(input, "directive"),
        .recall = bool_of(input, "recall"),
        .sampling = sampling_of(input.at("sampling")),
    }));
  };
  ops["model_config.ResolvedSpeech"] = [](const Value& input, CaseContext&) {
    return ok(golden(ResolvedSpeech{
        .model = str_of(input, "model"),
        .fallback_model = strings_of(input.at("fallback_model")),
        .temperature = f64_of(input, "temperature"),
        .max_tokens = u32_of(input, "max_tokens"),
        .sampling = sampling_of(input.at("sampling")),
        .base = str_of(input, "base"),
    }));
  };
  ops["model_config.ResolvedVideoPromptCompose"] = [](const Value& input, CaseContext&) {
    return ok(golden(ResolvedVideoPromptCompose{
        .model = str_of(input, "model"),
        .fallback_model = strings_of(input.at("fallback_model")),
        .temperature = f64_of(input, "temperature"),
        .max_tokens = u32_of(input, "max_tokens"),
        .prompt = str_of(input, "prompt"),
        .timeout = duration_of(input.at("timeout")),
        .sampling = sampling_of(input.at("sampling")),
    }));
  };
  ops["model_config.ResolvedImagePromptCompose"] = [](const Value& input, CaseContext&) {
    std::optional<std::string> variant_key;
    if (input.at("variant_key").is_string()) {
      variant_key = input.at("variant_key").get<std::string>();
    }
    return ok(golden(ResolvedImagePromptCompose{
        .model = str_of(input, "model"),
        .fallback_model = strings_of(input.at("fallback_model")),
        .temperature = f64_of(input, "temperature"),
        .max_tokens = u32_of(input, "max_tokens"),
        .compose_prompt = str_of(input, "compose_prompt"),
        .retry_depth = u32_of(input, "retry_depth"),
        .variant_key = std::move(variant_key),
        .sampling = sampling_of(input.at("sampling")),
    }));
  };
  ops["model_config.ResolvedPde"] = [](const Value& input, CaseContext&) {
    return ok(golden(ResolvedPde{
        .model = str_of(input, "model"),
        .fallback_model = strings_of(input.at("fallback_model")),
        .temperature = f64_of(input, "temperature"),
        .max_tokens = u32_of(input, "max_tokens"),
        .decision_prompt = str_of(input, "decision_prompt"),
        .retry_depth = u32_of(input, "retry_depth"),
        .structured_output = bool_of(input, "structured_output"),
        .sampling = sampling_of(input.at("sampling")),
        .timeout = duration_of(input.at("timeout")),
    }));
  };
  ops["model_config.ResolvedGroupDirector"] = [](const Value& input, CaseContext&) {
    return ok(golden(ResolvedGroupDirector{
        .model = str_of(input, "model"),
        .fallback_model = strings_of(input.at("fallback_model")),
        .temperature = f64_of(input, "temperature"),
        .max_tokens = u32_of(input, "max_tokens"),
        .director_prompt = str_of(input, "director_prompt"),
        .structured_output = bool_of(input, "structured_output"),
        .sampling = sampling_of(input.at("sampling")),
    }));
  };
  ops["model_config.ResolvedProductQa"] = [](const Value& input, CaseContext&) {
    return ok(golden(ResolvedProductQa{
        .model = str_of(input, "model"),
        .fallback_model = strings_of(input.at("fallback_model")),
        .temperature = f64_of(input, "temperature"),
        .max_tokens = u32_of(input, "max_tokens"),
        .answer_prompt = str_of(input, "answer_prompt"),
        .retry_depth = u32_of(input, "retry_depth"),
        .sampling = sampling_of(input.at("sampling")),
    }));
  };
  ops["model_config.ResolvedWardrobe"] = [](const Value& input, CaseContext&) {
    return ok(golden(ResolvedWardrobe{
        .model = str_of(input, "model"),
        .fallback_model = strings_of(input.at("fallback_model")),
        .temperature = f64_of(input, "temperature"),
        .max_tokens = u32_of(input, "max_tokens"),
        .steward_prompt = str_of(input, "steward_prompt"),
        .retry_depth = u32_of(input, "retry_depth"),
        .sampling = sampling_of(input.at("sampling")),
    }));
  };
  ops["model_config.ResolvedReaction"] = [](const Value& input, CaseContext&) {
    return ok(golden(ResolvedReaction{
        .model = str_of(input, "model"),
        .fallback_model = strings_of(input.at("fallback_model")),
        .temperature = f64_of(input, "temperature"),
        .max_tokens = u32_of(input, "max_tokens"),
        .prompt = str_of(input, "prompt"),
        .probability = f64_of(input, "probability"),
        .sampling = sampling_of(input.at("sampling")),
    }));
  };
  ops["model_config.ResolvedScene"] = [](const Value& input, CaseContext&) {
    return ok(golden(ResolvedScene{
        .model = str_of(input, "model"),
        .fallback_model = strings_of(input.at("fallback_model")),
        .temperature = f64_of(input, "temperature"),
        .max_tokens = u32_of(input, "max_tokens"),
        .prompt = str_of(input, "prompt"),
        .retry_depth = u32_of(input, "retry_depth"),
        .sampling = sampling_of(input.at("sampling")),
    }));
  };
  ops["model_config.ResolvedExtract"] = [](const Value& input, CaseContext&) {
    return ok(golden(ResolvedExtract{
        .model = str_of(input, "model"),
        .fallback_model = strings_of(input.at("fallback_model")),
        .temperature = f64_of(input, "temperature"),
        .max_tokens = u32_of(input, "max_tokens"),
        .extract_prompt = str_of(input, "extract_prompt"),
        .retry_depth = u32_of(input, "retry_depth"),
        .sampling = sampling_of(input.at("sampling")),
    }));
  };
  ops["model_config.ResolvedWorldDirector"] = [](const Value& input, CaseContext&) {
    return ok(golden(ResolvedWorldDirector{
        .model = str_of(input, "model"),
        .fallback_model = strings_of(input.at("fallback_model")),
        .temperature = f64_of(input, "temperature"),
        .max_tokens = u32_of(input, "max_tokens"),
        .director_prompt = str_of(input, "director_prompt"),
        .retry_depth = u32_of(input, "retry_depth"),
        .structured_output = bool_of(input, "structured_output"),
        .interval_hours = u32_of(input, "interval_hours"),
        .retention_days = u32_of(input, "retention_days"),
        .sampling = sampling_of(input.at("sampling")),
    }));
  };
  ops["model_config.ResolvedWorldComment"] = [](const Value& input, CaseContext&) {
    return ok(golden(ResolvedWorldComment{
        .model = str_of(input, "model"),
        .fallback_model = strings_of(input.at("fallback_model")),
        .temperature = f64_of(input, "temperature"),
        .max_tokens = u32_of(input, "max_tokens"),
        .comment_prompt = str_of(input, "comment_prompt"),
        .retry_depth = u32_of(input, "retry_depth"),
        .structured_output = bool_of(input, "structured_output"),
        .round_secs = u64_of(input, "round_secs"),
        .sampling = sampling_of(input.at("sampling")),
    }));
  };
  ops["model_config.ResolvedWorldReply"] = [](const Value& input, CaseContext&) {
    return ok(golden(ResolvedWorldReply{
        .model = str_of(input, "model"),
        .fallback_model = strings_of(input.at("fallback_model")),
        .temperature = f64_of(input, "temperature"),
        .max_tokens = u32_of(input, "max_tokens"),
        .reply_prompt = str_of(input, "reply_prompt"),
        .retry_depth = u32_of(input, "retry_depth"),
        .debounce_secs = u64_of(input, "debounce_secs"),
        .thread_cooldown_secs = u64_of(input, "thread_cooldown_secs"),
        .daily_cap = u32_of(input, "daily_cap"),
        .reply_window_secs = u64_of(input, "reply_window_secs"),
        .sampling = sampling_of(input.at("sampling")),
    }));
  };
  ops["model_config.ResolvedWorldStories"] = [](const Value& input, CaseContext&) {
    return ok(golden(ResolvedWorldStories{
        .model = str_of(input, "model"),
        .fallback_model = strings_of(input.at("fallback_model")),
        .temperature = f64_of(input, "temperature"),
        .max_tokens = u32_of(input, "max_tokens"),
        .director_prompt = str_of(input, "director_prompt"),
        .retry_depth = u32_of(input, "retry_depth"),
        .structured_output = bool_of(input, "structured_output"),
        .interval_hours = u32_of(input, "interval_hours"),
        .retention_days = u32_of(input, "retention_days"),
        .active_window_hours = u32_of(input, "active_window_hours"),
        .context_days = u32_of(input, "context_days"),
        .sampling = sampling_of(input.at("sampling")),
    }));
  };
}

OpTable model_config_tasks_a_ops() {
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
  ops["model_config.ModelConfig::has_task"] = [](const Value& input, CaseContext&) {
    const ModelConfig config = config_of(input);
    Value present = Value::array();
    for (const Value& name : input.at("names")) {
      present.push_back(config.has_task(name.get_ref<const std::string&>()));
    }
    return ok(std::move(present));
  };
  add_struct_ops(ops);
  return ops;
}

} // namespace

TEST_CASE("golden::model_config_tasks_a") {
  run_area("model_config_tasks_a", model_config_tasks_a_ops());
}

} // namespace eros::llm::testing
