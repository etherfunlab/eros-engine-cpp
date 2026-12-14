// SPDX-License-Identifier: MIT
#include "support/openrouter_case.hpp"

#include "eros/llm/failure.hpp"
#include "eros/llm/openrouter.hpp"

#include "support/embedding_case.hpp"
#include "support/llm_error_recipe.hpp"

#include <boost/asio/io_context.hpp>

#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

namespace eros::llm::testing {

using core::Json;
using core::Value;

namespace {

Value optional_text(const std::optional<std::string>& text) {
  return text ? Value(*text) : Value(nullptr);
}

Value failures_golden(const std::vector<failure::AttemptFailure>& failures) {
  Value list = Value::array();
  for (const failure::AttemptFailure& failure : failures) {
    const Json written = failure;
    list.push_back(Value(written));
  }
  return list;
}

} // namespace

Value chat_response_golden(const openrouter::ChatResponse& response) {
  return Value::object({
      {"reply", response.reply},
      {"generation_id", optional_text(response.generation_id)},
      {"model", optional_text(response.model)},
      {"served_hop", optional_text(response.served_hop)},
      {"usage", response.usage ? *response.usage : Value(nullptr)},
      {"finish_reason", optional_text(response.finish_reason)},
      {"failures", failures_golden(response.failures)},
  });
}

Value llm_error_golden(const LlmError& error) {
  Value golden = Value::object({
      {"kind", llm_error_kind(error)},
      {"text", to_string(error)},
  });
  if (const auto* chain = std::get_if<LlmError::Chain>(&error.value)) {
    golden["failures"] = failures_golden(chain->failures);
  }
  return golden;
}

Value chat_result_golden(const std::expected<openrouter::ChatResponse, LlmError>& result) {
  if (!result) {
    return Value::object({{"Err", llm_error_golden(result.error())}});
  }
  return Value::object({{"Ok", chat_response_golden(*result)}});
}

std::string vision_task() {
  boost::asio::io_context io;
  const auto client = openrouter::OpenRouterClient::with_base_url(std::string{}, "http://unused");
  openrouter::VisionRequest request;
  request.model = "m";
  const auto result = run_embedding(io, client.execute_vision(std::move(request)));
  if (result) {
    throw std::logic_error("a client without a key must fail");
  }
  const auto* chain = std::get_if<LlmError::Chain>(&result.error().value);
  if (chain == nullptr || chain->failures.empty()) {
    throw std::logic_error("a chain error with a failure");
  }
  const auto* gateway = std::get_if<failure::GatewayError>(&chain->failures.front().value);
  if (gateway == nullptr) {
    throw std::logic_error("a gateway failure");
  }
  return gateway->task;
}

} // namespace eros::llm::testing
