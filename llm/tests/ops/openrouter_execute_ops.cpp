// SPDX-License-Identifier: MIT
// `openrouter.OpenRouterClient::*`: the client's non-streaming calls over a fake provider. The
// input and answer shapes are described in `tools/llm-golden/src/ops/openrouter_execute.rs`.

#include "serde_json_reader.hpp"

#include "eros/llm/byok.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/llm/provider.hpp"

#include "support/embedding_case.hpp"
#include "support/golden_runner.hpp"
#include "support/openrouter_case.hpp"

#include <boost/asio/io_context.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace eros::llm::testing {

namespace {

using core::Value;

// The member `name` of `object`, or null when it has none.
const Value& field(const Value& object, const char* name) {
  static const Value NULL_VALUE;
  const auto found = object.find(name);
  return found == object.end() ? NULL_VALUE : *found;
}

std::string text_of(const Value& object, const char* name) {
  const Value& value = field(object, name);
  return value.is_string() ? value.get<std::string>() : std::string{};
}

std::optional<std::string> optional_text_of(const Value& object, const char* name) {
  const Value& value = field(object, name);
  if (!value.is_string()) {
    return std::nullopt;
  }
  return value.get<std::string>();
}

std::vector<std::string> texts_of(const Value& list) {
  std::vector<std::string> texts;
  if (list.is_array()) {
    for (const Value& item : list) {
      if (item.is_string()) {
        texts.push_back(item.get<std::string>());
      }
    }
  }
  return texts;
}

std::uint32_t u32_field(const Value& object, const char* name) {
  const Value& value = field(object, name);
  return value.is_number_unsigned() ? value.get<std::uint32_t>() : 0U;
}

// A number read as the `f32` it is given for.
float float_field(const Value& object, const char* name) {
  const Value& value = field(object, name);
  return value.is_number() ? detail::f64_to_f32(value.get<double>()) : 0.0F;
}

std::optional<float> knob(const Value& object, const char* name) {
  const Value& value = field(object, name);
  if (!value.is_number()) {
    return std::nullopt;
  }
  return detail::f64_to_f32(value.get<double>());
}

model_config::Sampling sampling_of(const Value& value) {
  return model_config::Sampling{
      .top_p = knob(value, "top_p"),
      .frequency_penalty = knob(value, "frequency_penalty"),
      .presence_penalty = knob(value, "presence_penalty"),
      .repetition_penalty = knob(value, "repetition_penalty"),
  };
}

http::HeaderMap headers_of(const Value& list) {
  http::HeaderMap headers;
  if (list.is_array()) {
    for (const Value& pair : list) {
      headers.append(pair.at(0).get<std::string>(), pair.at(1).get<std::string>());
    }
  }
  return headers;
}

std::vector<model_config::BodyRule> body_rules_of(const Value& list) {
  std::vector<model_config::BodyRule> rules;
  if (list.is_array()) {
    for (const Value& item : list) {
      model_config::BodyRule rule;
      const Value& tasks = field(item, "tasks");
      if (tasks.is_array()) {
        rule.tasks = texts_of(tasks);
      }
      const Value& params = field(item, "params");
      if (params.is_object()) {
        rule.params = params.get<std::map<std::string, Value>>();
      }
      rules.push_back(std::move(rule));
    }
  }
  return rules;
}

std::unordered_map<std::string, provider::ProviderEndpoint> providers_of(const Value& map) {
  std::unordered_map<std::string, provider::ProviderEndpoint> providers;
  if (map.is_object()) {
    for (const auto& [name, entry] : map.items()) {
      providers.emplace(name, provider::ProviderEndpoint{
                                  .base_url = text_of(entry, "base_url"),
                                  .api_key = text_of(entry, "api_key"),
                                  .headers = headers_of(field(entry, "headers")),
                                  .body_rules = body_rules_of(field(entry, "body_rules")),
                              });
    }
  }
  return providers;
}

openrouter::OpenRouterClient client_of(const Value& spec) {
  auto providers = providers_of(field(spec, "providers"));
  const bool is_byok = field(spec, "byok").is_boolean() && field(spec, "byok").get<bool>();
  auto client = [&] {
    if (is_byok) {
      return openrouter::OpenRouterClient::byok(byok::build_http(true), providers);
    }
    if (field(spec, "base_url").is_string()) {
      return openrouter::OpenRouterClient::with_base_url(text_of(spec, "api_key"),
                                                         text_of(spec, "base_url"));
    }
    return openrouter::OpenRouterClient(text_of(spec, "api_key"));
  }();
  if (spec.contains("headers")) {
    client = std::move(client).with_openrouter_headers(headers_of(spec.at("headers")));
  }
  if (spec.contains("chat_url")) {
    client = std::move(client).with_openrouter_chat_url(optional_text_of(spec, "chat_url"));
  }
  if (!is_byok && spec.contains("providers")) {
    client = std::move(client).with_providers(std::move(providers));
  }
  if (spec.contains("body_rules")) {
    client = std::move(client).with_openrouter_body_rules(body_rules_of(spec.at("body_rules")));
  }
  return client;
}

openrouter::ChatRequest chat_request(const Value& value) {
  openrouter::ChatRequest request;
  request.model = text_of(value, "model");
  request.fallback_model = texts_of(field(value, "fallback_model"));
  const Value& messages = field(value, "messages");
  if (messages.is_array()) {
    for (const Value& message : messages) {
      openrouter::ChatMessage entry{
          .role = text_of(message, "role"),
          .content = text_of(message, "content"),
      };
      request.messages.push_back(std::move(entry));
    }
  }
  request.temperature = float_field(value, "temperature");
  request.sampling = sampling_of(field(value, "sampling"));
  request.max_tokens = u32_field(value, "max_tokens");
  request.user = optional_text_of(value, "user");
  request.session_id = optional_text_of(value, "session_id");
  const Value& metadata = field(value, "metadata");
  if (metadata.is_object()) {
    request.metadata = metadata.get<std::map<std::string, Value>>();
  }
  const Value& response_format = field(value, "response_format");
  if (!response_format.is_null()) {
    request.response_format = response_format;
  }
  request.task = optional_text_of(value, "task");
  return request;
}

openrouter::VisionRequest vision_request(const Value& value) {
  openrouter::VisionRequest request;
  request.model = text_of(value, "model");
  request.fallback_model = texts_of(field(value, "fallback_model"));
  request.system_prompt = text_of(value, "system_prompt");
  request.image_url = text_of(value, "image_url");
  request.caption = optional_text_of(value, "caption");
  request.temperature = float_field(value, "temperature");
  request.max_tokens = u32_field(value, "max_tokens");
  request.sampling = sampling_of(field(value, "sampling"));
  request.task = optional_text_of(value, "task");
  return request;
}

Value answer(boost::asio::io_context& io, const openrouter::OpenRouterClient& client,
             const std::string& method, const Value& request) {
  if (method == "execute") {
    return chat_result_golden(run_embedding(io, client.execute(chat_request(request))));
  }
  if (method == "execute_vision") {
    return chat_result_golden(run_embedding(io, client.execute_vision(vision_request(request))));
  }
  throw std::invalid_argument("no method " + method);
}

OpResult single(const Value& input, const std::string& method) {
  // The pools of the client are destroyed before the context that opened their connections.
  boost::asio::io_context io;
  const auto client = client_of(input.at("client"));
  return ok(answer(io, client, method, input.at("request")));
}

OpResult calls(const Value& input) {
  boost::asio::io_context io;
  const auto client = client_of(input.at("client"));
  Value results = Value::array();
  for (const Value& call : input.at("calls")) {
    results.push_back(answer(io, client, call.at("method").get<std::string>(), call.at("request")));
  }
  return ok(std::move(results));
}

OpTable openrouter_execute_ops() {
  OpTable ops;
  ops["openrouter.OpenRouterClient::execute"] = [](const Value& input, CaseContext&) {
    return single(input, "execute");
  };
  ops["openrouter.OpenRouterClient::execute_vision"] = [](const Value& input, CaseContext&) {
    return single(input, "execute_vision");
  };
  ops["openrouter.OpenRouterClient::calls"] = [](const Value& input, CaseContext&) {
    return calls(input);
  };
  return ops;
}

} // namespace

TEST_CASE("golden::openrouter_execute") {
  run_area("openrouter_execute", openrouter_execute_ops());
}

} // namespace eros::llm::testing
