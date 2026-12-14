// SPDX-License-Identifier: MIT
// `model_config.*`: the schema types, loading and presets. The shapes are described in
// `tools/llm-golden/src/ops/model_config_types.rs`.

#include "model_config_internal.hpp"
#include "toml_bridge.hpp"

#include "eros/llm/model_config.hpp"

#include "support/case_config.hpp"
#include "support/golden_json.hpp"
#include "support/golden_model_config.hpp"
#include "support/golden_runner.hpp"
#include "support/llm_error_recipe.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace eros::llm::testing {

namespace {

using core::Json;
using core::Value;
using namespace model_config;

const std::string& text_field(const Value& input, const char* name) {
  return input.at(name).get_ref<const std::string&>();
}

// The `[tasks.t]` block of the document the input's `toml` holds, read as a whole config and not
// expanded.
TaskConfig task_of(const Value& input) {
  const auto document = detail::parse_toml(text_field(input, "toml"));
  if (!document) {
    throw std::invalid_argument("the document does not parse: " + document.error());
  }
  auto config = document->get<ModelConfig>();
  const auto found = config.tasks.find("t");
  if (found == config.tasks.end()) {
    throw std::invalid_argument("the document has no [tasks.t]");
  }
  return found->second;
}

EmbedTarget embed_target_of(const Value& value) {
  EmbedTarget target{.model = str_of(value, "model"), .route = {}};
  const Value& route = value.at("route");
  if (route.is_string() && route.get<std::string>() == "Voyage") {
    target.route = EmbedRoute{EmbedRoute::Voyage{}};
  } else if (route.is_string() && route.get<std::string>() == "OpenRouter") {
    target.route = EmbedRoute{EmbedRoute::OpenRouter{}};
  } else {
    target.route = EmbedRoute{EmbedRoute::Custom{str_of(route, "Custom")}};
  }
  return target;
}

OpTable model_config_types_ops() {
  OpTable ops;
  ops["model_config.ModelConfig::from_toml_str"] = [](const Value& input, CaseContext&) {
    const auto config = ModelConfig::from_toml_str(input.get_ref<const std::string&>());
    if (!config) {
      return llm_error_outcome(config.error());
    }
    return ok(golden(*config));
  };
  // The last line of a `TomlDecode` text: the message itself, after any position layout.
  ops["model_config.toml_decode_message"] = [](const Value& input, CaseContext&) {
    const auto config = ModelConfig::from_toml_str(input.get_ref<const std::string&>());
    if (config || !std::holds_alternative<LlmError::TomlDecode>(config.error().value)) {
      throw std::invalid_argument("expected a TomlDecode error");
    }
    std::string_view text = std::get<LlmError::TomlDecode>(config.error().value)._0;
    if (text.ends_with('\n')) {
      text.remove_suffix(1);
    }
    return ok(std::string{text.substr(text.rfind('\n') + 1)});
  };
  ops["model_config.ModelConfig::expand_presets"] = [](const Value& input, CaseContext&) {
    const auto document = detail::parse_toml(text_field(input, "toml"));
    if (!document) {
      throw std::invalid_argument("the TOML does not parse: " + document.error());
    }
    auto config = document->get<ModelConfig>();
    const std::uint64_t times =
        input.contains("times") ? input.at("times").get<std::uint64_t>() : 1;
    Value results = Value::array();
    for (std::uint64_t i = 0; i < times; ++i) {
      const auto expanded = config.expand_presets();
      results.push_back(expanded ? Value("Ok") : Value::object({{"Err", expanded.error()}}));
    }
    return ok(Value::object({{"results", std::move(results)}, {"config", golden(config)}}));
  };
  ops["model_config.ModelSpec::select"] = [](const Value& input, CaseContext&) {
    const TaskConfig task = task_of(input);
    const std::uint64_t calls =
        input.contains("calls") ? input.at("calls").get<std::uint64_t>() : 1;
    Value selected = Value::array();
    for (std::uint64_t i = 0; i < calls; ++i) {
      const auto id = task.model.select();
      selected.push_back(id ? Value(*id) : Value(nullptr));
    }
    return ok(std::move(selected));
  };
  ops["model_config.DisplayOverride::display"] = [](const Value& input, CaseContext&) {
    const TaskConfig task = task_of(input);
    if (!task.model_name_display_override) {
      return ok(nullptr);
    }
    const auto shown = task.model_name_display_override->display(text_field(input, "actual"));
    return ok(shown ? Value(*shown) : Value(nullptr));
  };
  ops["model_config.PromptSpec::select"] = [](const Value& input, CaseContext&) {
    const TaskConfig task = task_of(input);
    if (!task.filter_prompt) {
      throw std::invalid_argument("the task has no filter_prompt");
    }
    std::optional<std::string_view> variant;
    if (input.contains("variant") && input.at("variant").is_string()) {
      variant = input.at("variant").get_ref<const std::string&>();
    }
    const auto text = [](std::optional<std::string_view> view) {
      return view ? Value(std::string{*view}) : Value(nullptr);
    };
    return ok(Value::object({
        {"as_plain", text(task.filter_prompt->as_plain())},
        {"select", text(task.filter_prompt->select(variant))},
    }));
  };
  ops["model_config.FallbackSpec::into_vec"] = [](const Value& input, CaseContext&) {
    TaskConfig task = task_of(input);
    if (!task.fallback) {
      throw std::invalid_argument("the task has no fallback");
    }
    Value list = Value::array();
    for (const std::string& id : std::move(*task.fallback).into_vec()) {
      list.push_back(id);
    }
    return ok(std::move(list));
  };
  ops["model_config.OutputFilterTrigger::should_filter"] = [](const Value& input, CaseContext&) {
    const TaskConfig task = task_of(input);
    if (!task.trigger) {
      throw std::invalid_argument("the task has no trigger");
    }
    Value results = Value::array();
    for (const Value& probe : input.at("probes")) {
      std::vector<std::string_view> tags;
      for (const Value& tag : probe.at("tags")) {
        tags.emplace_back(tag.get_ref<const std::string&>());
      }
      std::optional<double> draw;
      if (probe.at("draw").is_number()) {
        draw = probe.at("draw").get<double>();
      }
      const auto fired = task.trigger->should_filter(text_field(probe, "model_id"), tags, draw);
      Value fired_json = nullptr;
      Value is_empty = nullptr;
      if (fired) {
        Json written;
        to_json(written, *fired);
        fired_json = Value(written);
        is_empty = fired->is_empty();
      }
      results.push_back(Value::object({
          {"turn_level_pass", task.trigger->turn_level_pass(draw, tags)},
          {"should_filter", std::move(fired_json)},
          {"is_empty", std::move(is_empty)},
      }));
    }
    return ok(std::move(results));
  };
  ops["model_config.Sampling"] = [](const Value& input, CaseContext&) {
    const TaskConfig task = task_of(input);
    return ok(golden(Sampling{
        .top_p = task.top_p,
        .frequency_penalty = task.frequency_penalty,
        .presence_penalty = task.presence_penalty,
        .repetition_penalty = task.repetition_penalty,
    }));
  };
  ops["model_config.style_preset"] = [](const Value& input, CaseContext&) {
    StyleKey key{};
    from_json(Json(input), key);
    return ok(std::string{style_preset(key)});
  };
  ops["model_config.check_header_pairs"] = [](const Value& input, CaseContext&) {
    std::map<std::string, std::string> headers;
    for (const auto& [name, value] : input.at("headers").items()) {
      headers.emplace(name, value.get<std::string>());
    }
    const auto result = check_header_pairs(text_field(input, "scope"), headers);
    return ok(result ? Value::object({{"Ok", nullptr}}) : Value::object({{"Err", result.error()}}));
  };
  ops["model_config.ProviderEntry::header_map"] = [](const Value& input, CaseContext&) {
    const auto document = detail::parse_toml(input.get_ref<const std::string&>());
    if (!document) {
      throw std::invalid_argument("the TOML does not parse: " + document.error());
    }
    const auto entry = document->get<ProviderEntry>();
    const http::HeaderMap headers = entry.header_map();
    Value pairs = Value::array();
    for (const auto& [name, value] : headers.entries()) {
      pairs.push_back(Value::array({name, value}));
    }
    return ok(Value::object({{"entries", std::move(pairs)}, {"is_empty", entry.is_empty()}}));
  };
  ops["model_config.constants"] = [](const Value&, CaseContext&) {
    const auto text = [](std::string_view constant) { return std::string{constant}; };
    const auto texts = [](const auto& names) {
      Value list = Value::array();
      for (const std::string_view name : names) {
        list.push_back(std::string{name});
      }
      return list;
    };
    return ok(Value::object({
        {"STYLE_REALISTIC", text(STYLE_REALISTIC)},
        {"STYLE_SEMI_REALISTIC", text(STYLE_SEMI_REALISTIC)},
        {"STYLE_ANIME", text(STYLE_ANIME)},
        {"DEFAULT_VOICE_DIRECTIVE", text(DEFAULT_VOICE_DIRECTIVE)},
        {"VOICE_SPEECH_BASE_AUDIO_TAGS", text(detail::VOICE_SPEECH_BASE_AUDIO_TAGS)},
        {"AUDIO_TAGS_ADDENDUM", text(AUDIO_TAGS_ADDENDUM)},
        {"DEFAULT_SPEECH_BASE", text(DEFAULT_SPEECH_BASE)},
        {"SPEECH_MODE_VERBATIM", text(SPEECH_MODE_VERBATIM)},
        {"SPEECH_MODE_REWRITE", text(SPEECH_MODE_REWRITE)},
        {"SPEECH_TAGS_GUIDANCE", text(SPEECH_TAGS_GUIDANCE)},
        {"DEFAULT_COMPOSE_PROMPT", text(detail::DEFAULT_COMPOSE_PROMPT)},
        {"DEFAULT_EDIT_PROMPT", text(detail::DEFAULT_EDIT_PROMPT)},
        {"DEFAULT_VIDEO_PROMPT", text(DEFAULT_VIDEO_PROMPT)},
        {"DEFAULT_VIDEO_TIMEOUT_SECS", DEFAULT_VIDEO_TIMEOUT_SECS},
        {"DEFAULT_PDE_TIMEOUT_SECS", DEFAULT_PDE_TIMEOUT_SECS},
        {"WARDROBE_TASK", text(WARDROBE_TASK)},
        {"REACTION_TASK", text(REACTION_TASK)},
        {"VIDEO_PROMPT_COMPOSE_TASK", text(VIDEO_PROMPT_COMPOSE_TASK)},
        {"DEFAULT_REACTION_PROBABILITY", golden_f64(DEFAULT_REACTION_PROBABILITY)},
        {"SCENE_DIRECTOR_TASK", text(SCENE_DIRECTOR_TASK)},
        {"SCENE_SECRETARY_TASK", text(SCENE_SECRETARY_TASK)},
        {"TIER_CONSUMING_TASKS", texts(TIER_CONSUMING_TASKS)},
        {"DREAMING_SCAN_TASK", text(DREAMING_SCAN_TASK)},
        {"ARC_REWRITE_TASK", text(ARC_REWRITE_TASK)},
        {"ACTIVITY_JUDGE_TASK", text(ACTIVITY_JUDGE_TASK)},
        {"ACTIVITY_JUDGE_MIN_TOKENS", ACTIVITY_JUDGE_MIN_TOKENS},
        {"KNOWN_CHAT_TASKS", texts(KNOWN_CHAT_TASKS)},
    }));
  };
  ops["model_config.ResolvedModel"] = [](const Value& input, CaseContext&) {
    ResolvedModel resolved;
    resolved.model = str_of(input, "model");
    resolved.fallback_model = strings_of(input.at("fallback_model"));
    resolved.temperature = f64_of(input, "temperature");
    resolved.sampling = sampling_of(input.at("sampling"));
    resolved.max_tokens = u32_of(input, "max_tokens");
    if (!input.at("allow_traits").is_null()) {
      resolved.allow_traits = strings_of(input.at("allow_traits"));
    }
    resolved.retry_depth = u32_of(input, "retry_depth");
    return ok(golden(resolved));
  };
  ops["model_config.ResolvedOutputFilter"] = [](const Value& input, CaseContext&) {
    ResolvedOutputFilter resolved;
    resolved.model = str_of(input, "model");
    resolved.fallback_model = strings_of(input.at("fallback_model"));
    resolved.temperature = f64_of(input, "temperature");
    resolved.max_tokens = u32_of(input, "max_tokens");
    resolved.filter_prompt = str_of(input, "filter_prompt");
    from_json(Json(input.at("trigger")), resolved.trigger);
    resolved.timing = str_of(input, "timing") == "before_extract" ? FilterTiming::BeforeExtract
                                                                  : FilterTiming::AfterExtract;
    resolved.retry_depth = u32_of(input, "retry_depth");
    resolved.sampling = sampling_of(input.at("sampling"));
    return ok(golden(resolved));
  };
  ops["model_config.ResolvedInputFilter"] = [](const Value& input, CaseContext&) {
    ResolvedInputFilter resolved;
    resolved.model = str_of(input, "model");
    resolved.fallback_model = strings_of(input.at("fallback_model"));
    resolved.temperature = f64_of(input, "temperature");
    resolved.max_tokens = u32_of(input, "max_tokens");
    resolved.filter_prompt = str_of(input, "filter_prompt");
    resolved.retry_depth = u32_of(input, "retry_depth");
    resolved.probability = f64_of(input, "probability");
    resolved.sampling = sampling_of(input.at("sampling"));
    return ok(golden(resolved));
  };
  ops["model_config.ResolvedVision"] = [](const Value& input, CaseContext&) {
    ResolvedVision resolved;
    resolved.model = str_of(input, "model");
    resolved.fallback_model = strings_of(input.at("fallback_model"));
    resolved.temperature = f64_of(input, "temperature");
    resolved.max_tokens = u32_of(input, "max_tokens");
    resolved.describe_prompt = str_of(input, "describe_prompt");
    resolved.retry_depth = u32_of(input, "retry_depth");
    resolved.sampling = sampling_of(input.at("sampling"));
    return ok(golden(resolved));
  };
  ops["model_config.ResolvedEmbedding"] = [](const Value& input, CaseContext&) {
    ResolvedEmbedding resolved{
        .read = embed_target_of(input.at("read")),
        .write = embed_target_of(input.at("write")),
    };
    return ok(golden(resolved));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::model_config_types") {
  run_area("model_config_types", model_config_types_ops());
}

} // namespace eros::llm::testing
