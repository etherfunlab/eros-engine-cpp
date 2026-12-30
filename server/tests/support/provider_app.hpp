// SPDX-License-Identifier: MIT
#pragma once

// The state of a server whose chat and embedding calls go to a fake provider the test started.

#include "app_state.hpp"
#include "config/env.hpp"
#include "support/app_test.hpp"
#include "support/fake_provider.hpp"

#include "eros/core/json.hpp"
#include "eros/llm/embedding.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/store/pool.hpp"

#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::testing {

// The script of a fake provider with `rules`.
inline core::Value script(const std::vector<core::Value>& rules) {
  core::Value out;
  out["rules"] = core::Value::array();
  for (const core::Value& rule : rules) {
    out["rules"].push_back(rule);
  }
  return out;
}

// `[tasks.chat_companion]` with one model.
inline constexpr std::string_view kOneModel = R"(
[tasks.chat_companion]
model = "fake/primary"
temperature = 0.8
max_tokens = 400
)";

// `test_state` with `chat_task` for its chat model and every provider call sent to `provider`.
inline AppState
provider_state(store::Pool pool, const llm::testing::FakeProvider& provider,
               std::string_view chat_task = kOneModel,
               std::shared_ptr<const config::Env> env = std::make_shared<config::Env>()) {
  const std::string base = provider.base_url();
  auto config = llm::model_config::ModelConfig::from_toml_str(
      std::format("[providers.openrouter]\nchat = \"{0}/api/v1/chat/completions\"\n"
                  "embeddings = \"{0}/v1/embeddings\"\n\n"
                  "[tasks.embedding]\nmodel = \"fake/embed@openrouter\"\n{1}",
                  base, chat_task));
  if (!config) {
    throw std::runtime_error("model config: " + to_string(config.error()));
  }
  auto embed = llm::embedding::EmbeddingRouter::from_config_with(
      *config, [](std::string_view) { return std::optional<std::string>{"test-key"}; });
  if (!embed) {
    throw std::runtime_error("embedding: " + to_string(embed.error()));
  }
  auto output_regex = config->compile_output_regex();
  if (!output_regex) {
    throw std::runtime_error("output_regex: " + output_regex.error());
  }
  AppState state = test_state(std::move(pool), std::move(env));
  state.openrouter = std::make_shared<const llm::openrouter::OpenRouterClient>(
      llm::openrouter::OpenRouterClient("test-key")
          .with_openrouter_chat_url(config->openrouter_chat_url())
          .with_providers(config->build_providers())
          .with_openrouter_body_rules(config->openrouter_body_rules()));
  state.embed = std::make_shared<const llm::embedding::EmbeddingRouter>(std::move(*embed));
  state.output_regex = std::make_shared<const std::vector<llm::model_config::CompiledRegexRule>>(
      std::move(*output_regex));
  state.model_config = std::make_shared<const llm::model_config::ModelConfig>(std::move(*config));
  return state;
}

} // namespace eros::server::testing
