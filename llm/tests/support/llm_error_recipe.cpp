// SPDX-License-Identifier: MIT
#include "support/llm_error_recipe.hpp"

#include "serde_json_reader.hpp"

#include "eros/llm/decode_error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/http_error.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::testing {

namespace {

using core::Value;

std::optional<std::string> optional_text(const Value& object, std::string_view key) {
  const Value* field = core::detail::find_field(object, key);
  if (field == nullptr || field->is_null()) {
    return std::nullopt;
  }
  return field->get<std::string>();
}

std::string text(const Value& value) { return value.get<std::string>(); }

http::HttpError http_error_from_recipe(const Value& recipe) {
  const std::string kind = text(recipe.at("kind"));
  // A request that cannot connect names the URL it was sent to; the other two kinds name none.
  if (kind == "Request") {
    return http::HttpError{
        .kind = http::HttpError::Kind::Request,
        .url = text(recipe.at("url")),
        .connect = true,
    };
  }
  if (kind == "Builder") {
    return http::HttpError{.kind = http::HttpError::Kind::Builder};
  }
  if (kind == "Decode") {
    return http::HttpError{.kind = http::HttpError::Kind::Decode};
  }
  throw std::invalid_argument("unknown Http recipe kind " + kind);
}

// The error of reading `body` as a `u32`.
DecodeError decode_error_from_recipe(const std::string& body) {
  const auto read = [](detail::JsonReader& reader) { return reader.read_u32(); };
  auto decoded = detail::from_str<std::uint32_t>(body, read);
  if (decoded) {
    throw std::invalid_argument("the Decode recipe " + body + " is a u32");
  }
  return decoded.error();
}

} // namespace

openrouter::ParsedErrorBody parsed_body_from_recipe(const Value& body) {
  return openrouter::ParsedErrorBody{
      .code = optional_text(body, "code"),
      .error_type = optional_text(body, "error_type"),
      .provider_code = optional_text(body, "provider_code"),
      .message = text(body.at("message")),
  };
}

error::LlmError llm_error_from_recipe(const Value& recipe) {
  if (!recipe.is_object() || recipe.size() != 1) {
    throw std::invalid_argument("a recipe is a one-key object: " + recipe.dump());
  }
  const std::string& variant = recipe.begin().key();
  const Value& payload = recipe.begin().value();
  if (variant == "Status") {
    std::optional<std::uint32_t> retry_after;
    if (const Value& seconds = payload.at("retry_after"); !seconds.is_null()) {
      retry_after = seconds.get<std::uint32_t>();
    }
    error::LlmError::Status status{
        ._0 = payload.at("status").get<std::uint16_t>(),
        ._1 = parsed_body_from_recipe(payload.at("body")),
        ._2 = retry_after,
    };
    return error::LlmError{std::move(status)};
  }
  if (variant == "Provider") {
    return error::LlmError{error::LlmError::Provider{parsed_body_from_recipe(payload)}};
  }
  if (variant == "Decode") {
    return error::LlmError{error::LlmError::Decode{decode_error_from_recipe(text(payload))}};
  }
  if (variant == "Http") {
    return error::LlmError{error::LlmError::Http{http_error_from_recipe(payload)}};
  }
  if (variant == "TomlDecode") {
    return error::LlmError{error::LlmError::TomlDecode{text(payload)}};
  }
  if (variant == "Io") {
    return error::LlmError{error::LlmError::Io{text(payload)}};
  }
  if (variant == "Config") {
    return error::LlmError{error::LlmError::Config{text(payload)}};
  }
  if (variant == "StreamParse") {
    return error::LlmError{error::LlmError::StreamParse{text(payload)}};
  }
  if (variant == "Stream") {
    return error::LlmError{error::LlmError::Stream{text(payload)}};
  }
  if (variant == "Garbled") {
    error::LlmError::Garbled garbled{
        .model = text(payload.at("model")),
        .raw = text(payload.at("raw")),
        .finish_reason = optional_text(payload, "finish_reason"),
    };
    return error::LlmError{std::move(garbled)};
  }
  if (variant == "Chain") {
    // The failures are `AttemptFailure`s as serde writes them.
    const core::Json written(payload);
    auto failures = written.get<std::vector<failure::AttemptFailure>>();
    return error::LlmError{error::LlmError::Chain{std::move(failures)}};
  }
  throw std::invalid_argument("unknown LlmError recipe " + variant);
}

std::string llm_error_kind(const error::LlmError& error) {
  static constexpr std::array<std::string_view, 11> KINDS{
      "Http",     "Status",      "Decode", "TomlDecode", "Io",    "Config",
      "Provider", "StreamParse", "Stream", "Garbled",    "Chain",
  };
  return std::string{KINDS.at(error.value.index())};
}

OpResult llm_error_outcome(const error::LlmError& error) {
  return testing::error(llm_error_kind(error), to_string(error));
}

Value parsed_body_golden(const openrouter::ParsedErrorBody& body) {
  const auto optional = [](const std::optional<std::string>& part) {
    return part ? Value(*part) : Value(nullptr);
  };
  return Value::object({
      {"code", optional(body.code)},
      {"error_type", optional(body.error_type)},
      {"provider_code", optional(body.provider_code)},
      {"message", body.message},
  });
}

} // namespace eros::llm::testing
