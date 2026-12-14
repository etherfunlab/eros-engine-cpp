// SPDX-License-Identifier: MIT
#include "eros/llm/voyage.hpp"

#include "http_request.hpp"
#include "rust_format.hpp"
#include "serde_json_reader.hpp"

#include "eros/core/text.hpp"
#include "eros/llm/decode_error.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/http_client.hpp"
#include "eros/llm/http_error.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::voyage {

namespace {

using detail::JsonReader;
using openrouter::ParsedErrorBody;

constexpr std::string_view BASE_URL = "https://api.voyageai.com/v1/embeddings";
constexpr std::string_view DEFAULT_MODEL = "voyage-4-lite";

// Voyage models with a FIXED output dimension, where the API's `output_dimension` parameter must
// not be sent. voyage-3-lite (the pre-voyage-4-era default, 512-dim, no longer recommended by
// Voyage) stays listed so a deployment that pins it keeps its pre-config wire unchanged.
constexpr std::array<std::string_view, 1> FIXED_DIM_MODELS = {"voyage-3-lite"};

LlmError config_error(std::string text) { return LlmError{LlmError::Config{std::move(text)}}; }

LlmError provider_error(std::string_view message) {
  return LlmError{LlmError::Provider{ParsedErrorBody::message_only(message)}};
}

// `output_dimension` for the wire: always 512 (the pgvector schema is VECTOR(512)), left out for
// fixed-dimension legacy models.
bool sends_output_dimension(std::string_view model) {
  return !std::ranges::any_of(FIXED_DIM_MODELS,
                              [model](std::string_view fixed) { return fixed == model; });
}

// The body of an embeddings request, as `EmbedRequest` serialises: its fields in declaration order.
std::string request_body(std::span<const std::string> input, std::string_view model,
                         std::string_view input_type) {
  std::string body = "{\"input\":" + detail::json_strings(input) +
                     ",\"model\":" + detail::json_string(model) +
                     ",\"input_type\":" + detail::json_string(input_type);
  if (sends_output_dimension(model)) {
    body += ",\"output_dimension\":" + std::to_string(EMBEDDING_DIM);
  }
  return body + "}";
}

// `Vec<f32>`.
std::vector<float> read_floats(JsonReader& reader) {
  std::vector<float> values;
  reader.begin_array("a sequence");
  while (reader.next_element()) {
    values.push_back(reader.read_f32());
  }
  return values;
}

// `EmbedData`: `{"embedding": [f32]}`, or the sequence of its one field.
std::vector<float> read_embed_data(JsonReader& reader) {
  if (reader.begin_struct("struct EmbedData")) {
    std::optional<std::vector<float>> embedding;
    while (const auto key = reader.next_key()) {
      if (*key == "embedding") {
        if (embedding) {
          reader.duplicate_field("embedding");
        }
        embedding = read_floats(reader);
      } else {
        reader.skip_value();
      }
    }
    if (!embedding) {
      reader.missing_field("embedding");
    }
    return *std::move(embedding);
  }
  if (!reader.next_element()) {
    reader.invalid_length(0, "struct EmbedData with 1 element");
  }
  std::vector<float> embedding = read_floats(reader);
  reader.end_array();
  return embedding;
}

// `data` of `EmbedResponse`, whose one field is `data: Vec<EmbedData>`.
std::vector<std::vector<float>> read_data(JsonReader& reader) {
  std::vector<std::vector<float>> data;
  reader.begin_array("a sequence");
  while (reader.next_element()) {
    data.push_back(read_embed_data(reader));
  }
  return data;
}

// `EmbedResponse`: `{"data": [...]}`, or the sequence of its one field.
std::vector<std::vector<float>> read_embed_response(JsonReader& reader) {
  if (reader.begin_struct("struct EmbedResponse")) {
    std::optional<std::vector<std::vector<float>>> data;
    while (const auto key = reader.next_key()) {
      if (*key == "data") {
        if (data) {
          reader.duplicate_field("data");
        }
        data = read_data(reader);
      } else {
        reader.skip_value();
      }
    }
    if (!data) {
      reader.missing_field("data");
    }
    return *std::move(data);
  }
  if (!reader.next_element()) {
    reader.invalid_length(0, "struct EmbedResponse with 1 element");
  }
  std::vector<std::vector<float>> data = read_data(reader);
  reader.end_array();
  return data;
}

// Whether `embedding` has the expected dimension.
std::expected<void, LlmError> check_dim(const std::vector<float>& embedding,
                                        std::string_view model) {
  if (embedding.size() != EMBEDDING_DIM) {
    return std::unexpected(provider_error(
        "voyage: model " + std::string{model} + " returned a " + std::to_string(embedding.size()) +
        "-dim embedding, expected " + std::to_string(EMBEDDING_DIM) +
        " (the pgvector schema is VECTOR(" + std::to_string(EMBEDDING_DIM) + "))"));
  }
  return {};
}

bool is_success(std::uint16_t status) { return status >= 200 && status < 300; }

// A Voyage batch response body as ordered vectors, exactly one embedding per input, each of the
// expected dimension.
std::expected<std::vector<std::vector<float>>, LlmError>
parse_embed_batch(std::string_view body, std::size_t expected, std::string_view model) {
  auto parsed = detail::from_str<std::vector<std::vector<float>>>(body, read_embed_response);
  if (!parsed) {
    return std::unexpected(provider_error("voyage: bad response: " + to_string(parsed.error())));
  }
  if (parsed->size() != expected) {
    return std::unexpected(provider_error("voyage: expected " + std::to_string(expected) +
                                          " embeddings, got " + std::to_string(parsed->size())));
  }
  for (const std::vector<float>& embedding : *parsed) {
    if (auto checked = check_dim(embedding, model); !checked) {
      return std::unexpected(std::move(checked.error()));
    }
  }
  return *std::move(parsed);
}

} // namespace

VoyageClient::VoyageClient(std::string api_key)
    : VoyageClient(std::move(api_key), std::string{BASE_URL}) {}

VoyageClient::VoyageClient(std::string api_key, std::string base_url)
    : api_key_(std::move(api_key)), base_url_(std::move(base_url)), model_(DEFAULT_MODEL) {}

VoyageClient VoyageClient::with_base_url(std::string api_key, std::string base_url) {
  return VoyageClient{std::move(api_key), std::move(base_url)};
}

VoyageClient VoyageClient::with_model(std::string model) && {
  model_ = std::move(model);
  return std::move(*this);
}

boost::asio::awaitable<std::expected<std::vector<float>, LlmError>>
VoyageClient::embed_document(std::string text) const {
  return embed_internal(*this, std::move(text), "document");
}

boost::asio::awaitable<std::expected<std::vector<float>, LlmError>>
VoyageClient::embed_query(std::string text) const {
  return embed_internal(*this, std::move(text), "query");
}

boost::asio::awaitable<std::expected<std::vector<float>, LlmError>>
VoyageClient::embed_internal(VoyageClient self, std::string text, std::string input_type) {
  if (self.api_key_.empty()) {
    co_return std::unexpected(config_error("voyage: api key not set"));
  }
  if (core::trim(text).empty()) {
    co_return std::unexpected(config_error("voyage: empty input text"));
  }

  const std::array<std::string, 1> input = {std::move(text)};
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model coroutines.
  auto sent = co_await detail::post_json_bearer(self.http_, self.base_url_, http::HeaderMap{},
                                                self.api_key_,
                                                request_body(input, self.model_, input_type));
  if (!sent) {
    co_return std::unexpected(LlmError{LlmError::Http{std::move(sent.error())}});
  }
  http::Response response = *std::move(sent);

  const std::uint16_t status = response.status();
  if (!is_success(status)) {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
    auto error_text = co_await response.text();
    co_return std::unexpected(
        detail::status_error(status, error_text ? *error_text : std::string{}));
  }

  // `Response::json`: the body as bytes, read as serde_json reads a slice.
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
  auto bytes = co_await detail::read_body(std::move(response));
  if (!bytes) {
    co_return std::unexpected(LlmError{LlmError::Http{std::move(bytes.error())}});
  }
  auto parsed = detail::from_slice<std::vector<std::vector<float>>>(*bytes, read_embed_response);
  if (!parsed) {
    co_return std::unexpected(
        LlmError{LlmError::Http{http::HttpError{.kind = http::HttpError::Kind::Decode}}});
  }
  if (parsed->empty()) {
    co_return std::unexpected(provider_error("voyage: empty data array"));
  }
  std::vector<float> embedding = std::move(parsed->front());
  if (auto checked = check_dim(embedding, self.model_); !checked) {
    co_return std::unexpected(std::move(checked.error()));
  }
  co_return embedding;
}

boost::asio::awaitable<std::expected<std::vector<std::vector<float>>, LlmError>>
VoyageClient::embed_documents(std::vector<std::string> texts) const {
  return embed_many(*this, std::move(texts));
}

boost::asio::awaitable<std::expected<std::vector<std::vector<float>>, LlmError>>
VoyageClient::embed_many(VoyageClient self, std::vector<std::string> texts) {
  if (texts.empty()) {
    co_return std::vector<std::vector<float>>{};
  }
  if (self.api_key_.empty()) {
    co_return std::unexpected(config_error("voyage: api key not set"));
  }
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model coroutines.
  auto sent = co_await detail::post_json_bearer(self.http_, self.base_url_, http::HeaderMap{},
                                                self.api_key_,
                                                request_body(texts, self.model_, "document"));
  if (!sent) {
    co_return std::unexpected(LlmError{LlmError::Http{std::move(sent.error())}});
  }
  http::Response response = *std::move(sent);
  const std::uint16_t status = response.status();
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
  auto text = co_await response.text();
  if (!text) {
    co_return std::unexpected(LlmError{LlmError::Http{std::move(text.error())}});
  }
  if (!is_success(status)) {
    co_return std::unexpected(detail::status_error(status, *text));
  }
  co_return parse_embed_batch(*text, texts.size(), self.model_);
}

std::string format_vector(std::span<const float> embedding) {
  std::string out = "[";
  for (std::size_t i = 0; i < embedding.size(); ++i) {
    if (i != 0) {
      out += ',';
    }
    out += detail::f32_fixed6(embedding[i]);
  }
  return out + "]";
}

} // namespace eros::llm::voyage
