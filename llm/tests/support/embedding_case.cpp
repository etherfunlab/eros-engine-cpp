// SPDX-License-Identifier: MIT
#include "support/embedding_case.hpp"

#include "support/golden_json.hpp"
#include "support/llm_error_recipe.hpp"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace eros::llm::testing {

using core::Value;

Value vector_golden(std::span<const float> vector) {
  Value head = Value::array();
  for (const float x : vector.first(std::min<std::size_t>(vector.size(), 3))) {
    head.push_back(golden_f32(x));
  }
  double sum = 0.0;
  for (const float x : vector) {
    sum += static_cast<double>(x);
  }
  return Value::object({
      {"len", vector.size()},
      {"head", std::move(head)},
      {"last", vector.empty() ? Value(nullptr) : golden_f32(vector.back())},
      {"sum", golden_f64(sum)},
  });
}

Value vectors_golden(const std::vector<std::vector<float>>& vectors) {
  Value list = Value::array();
  for (const std::vector<float>& vector : vectors) {
    list.push_back(vector_golden(vector));
  }
  return list;
}

std::vector<std::string> texts_of(const Value& input) {
  std::vector<std::string> texts;
  for (const Value& text : input.at("texts")) {
    texts.push_back(text.get<std::string>());
  }
  return texts;
}

OpResult embedding_outcome(const std::expected<std::vector<float>, LlmError>& answer) {
  if (!answer) {
    return llm_error_outcome(answer.error());
  }
  return ok(vector_golden(*answer));
}

OpResult embedding_outcome(const std::expected<std::vector<std::vector<float>>, LlmError>& answer) {
  if (!answer) {
    return llm_error_outcome(answer.error());
  }
  return ok(vectors_golden(*answer));
}

} // namespace eros::llm::testing
