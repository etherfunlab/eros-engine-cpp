// SPDX-License-Identifier: MIT
// `model_config.*` providers, removed-task gates, world prompts, output-regex compilation, and the
// boot sequence of the server. The shapes are described in
// `tools/llm-golden/src/ops/model_config_boot.rs`.

#include "eros/llm/model_config.hpp"

#include "model_config_internal.hpp"

#include "eros/llm/embedding.hpp"
#include "eros/llm/provider.hpp"
#include "support/case_config.hpp"
#include "support/golden_json.hpp"
#include "support/golden_model_config.hpp"
#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <exception>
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

// `compile_output_regex` met a pattern outside the regular-expression subset: the case is a
// `cpp: "refused"` one.
struct PatternRefused : std::exception {};

// The words that end the text of a `Refused` pattern error (`regex::to_string`).
constexpr std::string_view REFUSED_SUFFIX = "outside the supported regular-expression subset";

// `{"Ok": null}` or `{"Err": text}`.
Value verdict(const std::expected<void, std::string>& result) {
  return result ? Value::object({{"Ok", nullptr}}) : Value::object({{"Err", result.error()}});
}

// `[[name, value], …]` in iteration order.
Value golden_headers(const http::HeaderMap& headers) {
  Value pairs = Value::array();
  for (const auto& [name, value] : headers.entries()) {
    pairs.push_back(Value::array({name, value}));
  }
  return pairs;
}

// The methods the `ModelConfig::` ops and `calls` run.
constexpr std::array<std::string_view, 8> METHODS = {
    "validate_providers",     "build_providers",       "openrouter_chat_url",
    "openrouter_header_map",  "openrouter_body_rules", "validate_removed_tasks",
    "validate_world_prompts", "compile_output_regex",
};

Value golden_warnings(const std::vector<detail::ProviderWarning>& warnings) {
  Value list = Value::array();
  for (const detail::ProviderWarning& warning : warnings) {
    Value fields = Value::object({{"message", warning.message}});
    if (warning.provider) {
      fields["provider"] = *warning.provider;
    }
    if (warning.task) {
      fields["task"] = *warning.task;
    }
    list.push_back(std::move(fields));
  }
  return list;
}

bool flag_of(const Value& args, const char* name) { return args.at(name).get<bool>(); }

// What `method` returns on `config`, in golden form; `args` holds `include_town` and
// `include_stories`.
Value call_method(const ModelConfig& config, std::string_view method, const Value& args) {
  if (method == "validate_providers") {
    std::vector<detail::ProviderWarning> warnings;
    const auto result = detail::validate_providers_with(config, detail::env_var, &warnings);
    return Value::object({{"verdict", verdict(result)}, {"warnings", golden_warnings(warnings)}});
  }
  if (method == "build_providers") {
    Value providers = Value::object();
    for (const auto& [name, endpoint] : config.build_providers()) {
      Value rules = Value::array();
      for (const BodyRule& rule : endpoint.body_rules) {
        rules.push_back(golden(rule));
      }
      providers[name] = Value::object({
          {"base_url", endpoint.base_url},
          {"api_key", endpoint.api_key},
          {"headers", golden_headers(endpoint.headers)},
          {"body_rules", std::move(rules)},
      });
    }
    return providers;
  }
  if (method == "openrouter_chat_url") {
    const auto url = config.openrouter_chat_url();
    return url ? Value(*url) : Value(nullptr);
  }
  if (method == "openrouter_header_map") {
    return golden_headers(config.openrouter_header_map());
  }
  if (method == "openrouter_body_rules") {
    Value rules = Value::array();
    for (const BodyRule& rule : config.openrouter_body_rules()) {
      rules.push_back(golden(rule));
    }
    return rules;
  }
  if (method == "validate_removed_tasks") {
    return verdict(config.validate_removed_tasks());
  }
  if (method == "validate_world_prompts") {
    return verdict(config.validate_world_prompts(flag_of(args, "include_town"),
                                                 flag_of(args, "include_stories")));
  }
  if (method == "compile_output_regex") {
    const auto compiled = config.compile_output_regex();
    if (!compiled) {
      if (compiled.error().ends_with(REFUSED_SUFFIX)) {
        throw PatternRefused{};
      }
      return Value::object({{"Err", compiled.error()}});
    }
    Value rules = Value::array();
    for (const CompiledRegexRule& rule : *compiled) {
      rules.push_back(Value::object({
          {"models", rule.models},
          {"regex", std::string{rule.regex.as_str()}},
          {"replacement", rule.replacement},
      }));
    }
    return Value::object({{"Ok", std::move(rules)}});
  }
  throw std::invalid_argument("no method " + std::string{method});
}

// The model-config part of the server's `build_state`, in its order.
OpResult boot_checks(const Value& input) {
  const auto failed = [](std::string_view check, std::optional<std::string> text) {
    Value result = Value::object({{"check", std::string{check}}});
    if (text) {
      result["text"] = std::move(*text);
    }
    return ok(std::move(result));
  };
  // `build_state` reads the key before the config. It takes any value, an empty one included.
  if (!detail::env_var("OPENROUTER_API_KEY")) {
    return failed("OPENROUTER_API_KEY", "OPENROUTER_API_KEY is required");
  }
  std::optional<std::expected<ModelConfig, LlmError>> loaded;
  if (input.contains("file")) {
    loaded = ModelConfig::from_toml_file(
        std::filesystem::path{input.at("file").get_ref<const std::string&>()});
  } else if (input.contains("dir")) {
    loaded = ModelConfig::from_toml_dir(
        std::filesystem::path{input.at("dir").get_ref<const std::string&>()});
  } else {
    throw std::invalid_argument("boot_checks takes `file` or `dir`");
  }
  if (!*loaded) {
    return failed("load", std::nullopt);
  }
  const ModelConfig& config = **loaded;
  const Value no_world = Value::object();
  const Value& world = input.contains("world") ? input.at("world") : no_world;
  const auto world_flag = [&world](const char* name) {
    return world.contains(name) && world.at(name).get<bool>();
  };
  const bool world_disabled = world_flag("disabled");
  const bool town_disabled = world_flag("town_disabled");
  const bool stories_disabled = world_flag("stories_disabled");

  // The first check that fails ends the sequence.
  std::optional<OpResult> failure;
  const auto step = [&failure, &failed](std::string_view name, const auto& run) {
    if (failure) {
      return;
    }
    if (const std::expected<void, std::string> result = run(); !result) {
      failure = failed(name, result.error());
    }
  };
  step("validate_affinity_prompt_unset", [&] { return config.validate_affinity_prompt_unset(); });
  step("validate_structuring_prompt_unset",
       [&] { return config.validate_structuring_prompt_unset(); });
  step("validate_prompt_variants", [&] { return config.validate_prompt_variants(); });
  step("validate_extraction_prompts", [&] { return config.validate_extraction_prompts(); });
  step("validate_voice_model", [&] { return config.validate_voice_model(); });
  step("validate_speech_model", [&] { return config.validate_speech_model(); });
  step("validate_product_qa_prompt", [&] { return config.validate_product_qa_prompt(); });
  step("validate_providers", [&] { return config.validate_providers(); });
  step("validate_tier_blocks", [&] { return config.validate_tier_blocks(); });
  step("validate_sampling", [&] { return config.validate_sampling(); });
  step("validate_tones", [&] { return config.validate_tones(); });
  step("validate_reaction", [&] { return config.validate_reaction(); });
  step("validate_video_prompt_compose", [&] { return config.validate_video_prompt_compose(); });
  step("EmbeddingRouter::from_config", [&] -> std::expected<void, std::string> {
    const auto router = embedding::EmbeddingRouter::from_config(config);
    if (!router) {
      return std::unexpected{"embedding router construction failed: " + to_string(router.error())};
    }
    return {};
  });
  step("validate_removed_tasks", [&] { return config.validate_removed_tasks(); });
  step("validate_world_prompts", [&] -> std::expected<void, std::string> {
    if (world_disabled) {
      return {};
    }
    return config.validate_world_prompts(!town_disabled, !stories_disabled);
  });
  step("validate_group_director_prompt", [&] { return config.validate_group_director_prompt(); });
  step("validate_pde_timeout", [&] { return config.validate_pde_timeout(); });
  step("compile_output_regex", [&] -> std::expected<void, std::string> {
    const auto compiled = config.compile_output_regex();
    if (!compiled) {
      if (compiled.error().ends_with(REFUSED_SUFFIX)) {
        throw PatternRefused{};
      }
      return std::unexpected{compiled.error()};
    }
    return {};
  });
  if (failure) {
    return std::move(*failure);
  }
  return ok(Value("ok"));
}

OpTable model_config_boot_ops() {
  OpTable ops;
  for (const std::string_view method : METHODS) {
    ops["model_config.ModelConfig::" + std::string{method}] = [method](const Value& input,
                                                                       CaseContext&) {
      try {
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
      } catch (const PatternRefused&) {
        return refused();
      }
    };
  }
  ops["model_config.boot_checks"] = [](const Value& input, CaseContext&) {
    try {
      return boot_checks(input);
    } catch (const PatternRefused&) {
      return refused();
    }
  };
  return ops;
}

} // namespace

TEST_CASE("golden::model_config_boot") { run_area("model_config_boot", model_config_boot_ops()); }

} // namespace eros::llm::testing
