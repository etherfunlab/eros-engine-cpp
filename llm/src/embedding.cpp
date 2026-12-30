// SPDX-License-Identifier: MIT
#include "eros/llm/embedding.hpp"

#include "embedding_internal.hpp"
#include "http_request.hpp"
#include "model_config_internal.hpp"

#include "eros/core/json_read.hpp"
#include "eros/core/text.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/http_error.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/llm/voyage.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::embedding {

namespace {

using core::json::JsonReader;
using model_config::EmbedRoute;
using model_config::EmbedTarget;
using model_config::ModelConfig;
using openrouter::ParsedErrorBody;
using voyage::EMBEDDING_DIM;

LlmError config_error(std::string text) { return LlmError{LlmError::Config{std::move(text)}}; }

LlmError provider_error(std::string_view message) {
  return LlmError{LlmError::Provider{ParsedErrorBody::message_only(message)}};
}

// One row of a response: its vector, and the `index` it names when it does.
struct WireData {
  std::vector<float> embedding;
  std::optional<std::size_t> index;
};

// `Vec<f32>`.
std::vector<float> read_floats(JsonReader& reader) {
  std::vector<float> values;
  reader.begin_array("a sequence");
  while (reader.next_element()) {
    values.push_back(reader.read_f32());
  }
  return values;
}

// `Option<usize>`.
std::optional<std::size_t> read_index(JsonReader& reader) {
  if (reader.read_null()) {
    return std::nullopt;
  }
  return reader.read_usize();
}

// `WireData`: `{"embedding": [f32], "index"?: usize | null}`, or the sequence of its fields
// (`index` is `#[serde(default)]`).
WireData read_wire_data(JsonReader& reader) {
  WireData row;
  if (reader.begin_struct("struct WireData")) {
    bool embedding = false;
    bool index = false;
    while (const auto key = reader.next_key()) {
      if (*key == "embedding") {
        if (embedding) {
          reader.duplicate_field("embedding");
        }
        embedding = true;
        row.embedding = read_floats(reader);
      } else if (*key == "index") {
        if (index) {
          reader.duplicate_field("index");
        }
        index = true;
        row.index = read_index(reader);
      } else {
        reader.skip_value();
      }
    }
    if (!embedding) {
      reader.missing_field("embedding");
    }
    return row;
  }
  if (!reader.next_element()) {
    reader.invalid_length(0, "struct WireData with 2 elements");
  }
  row.embedding = read_floats(reader);
  if (reader.next_element()) {
    row.index = read_index(reader);
    reader.end_array();
  }
  return row;
}

// `data` of `WireResponse`, a `Vec<WireData>`.
std::vector<WireData> read_data(JsonReader& reader) {
  std::vector<WireData> data;
  reader.begin_array("a sequence");
  while (reader.next_element()) {
    data.push_back(read_wire_data(reader));
  }
  return data;
}

// `WireResponse`: `{"data": [...]}`, or the sequence of its one field.
std::vector<WireData> read_wire_response(JsonReader& reader) {
  if (reader.begin_struct("struct WireResponse")) {
    std::optional<std::vector<WireData>> data;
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
    reader.invalid_length(0, "struct WireResponse with 1 element");
  }
  std::vector<WireData> data = read_data(reader);
  reader.end_array();
  return data;
}

// An OpenRouter-compatible embeddings response: exactly one embedding per input, re-ordered by
// `index` when it is present, every vector of the expected dimension.
std::expected<std::vector<std::vector<float>>, LlmError>
parse_response(std::string_view body, std::size_t expected, std::string_view model) {
  auto parsed = core::json::from_str<std::vector<WireData>>(body, read_wire_response);
  if (!parsed) {
    return std::unexpected(
        provider_error("embeddings: bad response: " + to_string(parsed.error())));
  }
  std::vector<WireData> data = *std::move(parsed);
  if (data.size() != expected) {
    return std::unexpected(provider_error("embeddings: expected " + std::to_string(expected) +
                                          " embeddings, got " + std::to_string(data.size())));
  }
  // `index` is optional on the wire; when present on every row it is honoured, but only as the
  // exact permutation 0..expected. A duplicate or shifted index set (`[0,0]`, `[1,2]`) would
  // silently associate vectors with the wrong inputs and persist them; that is a loud provider
  // error.
  if (std::ranges::all_of(data, [](const WireData& d) { return d.index.has_value(); })) {
    std::ranges::stable_sort(data, {}, [](const WireData& d) {
      return d.index.value_or(std::numeric_limits<std::size_t>::max());
    });
    for (std::size_t i = 0; i < data.size(); ++i) {
      if (data[i].index != i) {
        return std::unexpected(provider_error("embeddings: model " + std::string{model} +
                                              " returned indices that are not the permutation 0.." +
                                              std::to_string(expected) +
                                              " — refusing to associate vectors with inputs"));
      }
    }
  }
  std::vector<std::vector<float>> out;
  out.reserve(data.size());
  for (WireData& row : data) {
    out.push_back(std::move(row.embedding));
  }
  for (const std::vector<float>& v : out) {
    if (v.size() != EMBEDDING_DIM) {
      return std::unexpected(provider_error(
          "embeddings: model " + std::string{model} + " returned a " + std::to_string(v.size()) +
          "-dim embedding, expected " + std::to_string(EMBEDDING_DIM) +
          " (the pgvector schema is VECTOR(" + std::to_string(EMBEDDING_DIM) + "))"));
    }
  }
  return out;
}

using Embedding = std::expected<std::vector<float>, LlmError>;
using Embeddings = std::expected<std::vector<std::vector<float>>, LlmError>;
using Backend = std::variant<voyage::VoyageClient, EmbedHttpClient>;

// The backend that serves one target, over `env`.
std::expected<Backend, LlmError>
build_backend(const ModelConfig& config,
              const std::function<std::optional<std::string>(std::string_view)>& env,
              const EmbedTarget& target) {
  if (std::holds_alternative<EmbedRoute::Voyage>(target.route.value)) {
    std::string key = env("VOYAGE_API_KEY").value_or(std::string{});
    if (core::trim(key).empty()) {
      return std::unexpected(
          config_error("VOYAGE_API_KEY is unset or empty but the embedding config resolves to the "
                       "built-in Voyage client"));
    }
    return voyage::VoyageClient{std::move(key)}.with_model(target.model);
  }
  if (std::holds_alternative<EmbedRoute::OpenRouter>(target.route.value)) {
    std::string key = env("OPENROUTER_API_KEY").value_or(std::string{});
    if (key.empty()) {
      return std::unexpected(
          config_error("OPENROUTER_API_KEY is unset but [tasks.embedding] routes to @openrouter"));
    }
    const auto entry = config.providers.find("openrouter");
    std::string url{OPENROUTER_EMBEDDINGS_URL};
    http::HeaderMap headers;
    if (entry != config.providers.end()) {
      if (entry->second.embeddings) {
        url = *entry->second.embeddings;
      }
      headers = entry->second.header_map();
    }
    return EmbedHttpClient{std::move(url), std::move(key), std::move(headers), target.model};
  }
  const std::string& name = std::get<EmbedRoute::Custom>(target.route.value)._0;
  const auto entry = config.providers.find(name);
  if (entry == config.providers.end()) {
    return std::unexpected(config_error("embedding provider `" + name + "` is not declared"));
  }
  if (!entry->second.embeddings) {
    return std::unexpected(config_error("[providers]." + name + " declares no `embeddings` URL"));
  }
  const std::string var = detail::ascii_upper(name) + "_API_KEY";
  std::string key = env(var).value_or(std::string{});
  if (key.empty()) {
    return std::unexpected(config_error("$" + var + " is unset or empty"));
  }
  return EmbedHttpClient{*entry->second.embeddings, std::move(key), entry->second.header_map(),
                         target.model};
}

// `EmbedBackend::embed`.
boost::asio::awaitable<Embedding> embed_on(const Backend& backend, std::string text, bool query) {
  if (const auto* voyage = std::get_if<voyage::VoyageClient>(&backend)) {
    return query ? voyage->embed_query(std::move(text)) : voyage->embed_document(std::move(text));
  }
  return std::get<EmbedHttpClient>(backend).embed_one(std::move(text));
}

// `EmbedBackend::embed_batch`.
boost::asio::awaitable<Embeddings> embed_batch_on(const Backend& backend,
                                                  std::vector<std::string> texts) {
  if (const auto* voyage = std::get_if<voyage::VoyageClient>(&backend)) {
    return voyage->embed_documents(std::move(texts));
  }
  return std::get<EmbedHttpClient>(backend).embed_batch(std::move(texts));
}

} // namespace

EmbedHttpClient::EmbedHttpClient(std::string base_url, std::string api_key, http::HeaderMap headers,
                                 std::string model)
    : base_url_(std::move(base_url)), api_key_(std::move(api_key)), headers_(std::move(headers)),
      model_(std::move(model)) {}

boost::asio::awaitable<Embedding> EmbedHttpClient::embed_one(std::string text) const {
  return embed_single(*this, std::move(text));
}

boost::asio::awaitable<Embedding> EmbedHttpClient::embed_single(EmbedHttpClient self,
                                                                std::string text) {
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model coroutines.
  auto out = co_await post(std::move(self), std::vector<std::string>{std::move(text)});
  if (!out) {
    co_return std::unexpected(std::move(out.error()));
  }
  co_return std::move(out->front());
}

boost::asio::awaitable<Embeddings>
EmbedHttpClient::embed_batch(std::vector<std::string> texts) const {
  return post(*this, std::move(texts));
}

boost::asio::awaitable<Embeddings> EmbedHttpClient::post(EmbedHttpClient self,
                                                         std::vector<std::string> texts) {
  if (texts.empty()) {
    co_return std::vector<std::vector<float>>{};
  }
  if (self.api_key_.empty()) {
    co_return std::unexpected(config_error("embeddings: api key not set"));
  }
  // The body of `WireRequest`: its fields in declaration order. `dimensions` is always 512: the
  // pgvector schema is VECTOR(512), and common models default elsewhere (text-embedding-3-small
  // gives 1536), so the parameter is mandatory.
  std::string body = "{\"model\":" + detail::json_string(self.model_) +
                     ",\"input\":" + detail::json_strings(texts) +
                     ",\"dimensions\":" + std::to_string(EMBEDDING_DIM) + "}";
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model coroutines.
  auto sent = co_await detail::post_json_bearer(self.http_, self.base_url_, self.headers_,
                                                self.api_key_, std::move(body));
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
  if (status < 200 || status >= 300) {
    co_return std::unexpected(detail::status_error(status, *text));
  }
  co_return parse_response(*text, texts.size(), self.model_);
}

EmbeddingRouter::EmbeddingRouter(Backend read, Backend write)
    : read_(std::move(read)), write_(std::move(write)) {}

std::expected<EmbeddingRouter, LlmError> EmbeddingRouter::from_config(const ModelConfig& config) {
  return from_config_with(config, detail::env_var);
}

std::expected<EmbeddingRouter, LlmError> EmbeddingRouter::from_config_with(
    const ModelConfig& config,
    const std::function<std::optional<std::string>(std::string_view)>& env) {
  const model_config::ResolvedEmbedding resolved = config.resolve_embedding();
  auto read = build_backend(config, env, resolved.read);
  if (!read) {
    return std::unexpected(std::move(read.error()));
  }
  auto write = build_backend(config, env, resolved.write);
  if (!write) {
    return std::unexpected(std::move(write.error()));
  }
  return EmbeddingRouter{*std::move(read), *std::move(write)};
}

boost::asio::awaitable<Embedding> EmbeddingRouter::embed_query(std::string text) const {
  return embed_on(read_, std::move(text), true);
}

boost::asio::awaitable<Embedding> EmbeddingRouter::embed_document(std::string text) const {
  return embed_on(write_, std::move(text), false);
}

boost::asio::awaitable<Embeddings>
EmbeddingRouter::embed_documents(std::vector<std::string> texts) const {
  return embed_batch_on(write_, std::move(texts));
}

} // namespace eros::llm::embedding

namespace eros::llm::detail {

embedding::EmbeddingRouter EmbeddingProbe::with_voyage(voyage::VoyageClient read,
                                                       voyage::VoyageClient write) {
  return embedding::EmbeddingRouter{std::move(read), std::move(write)};
}

bool EmbeddingProbe::read_is_voyage(const embedding::EmbeddingRouter& router) {
  return std::holds_alternative<voyage::VoyageClient>(router.read_);
}

bool EmbeddingProbe::write_is_voyage(const embedding::EmbeddingRouter& router) {
  return std::holds_alternative<voyage::VoyageClient>(router.write_);
}

std::optional<std::string> EmbeddingProbe::read_url(const embedding::EmbeddingRouter& router) {
  if (const auto* client = std::get_if<embedding::EmbedHttpClient>(&router.read_)) {
    return client->base_url_;
  }
  return std::nullopt;
}

} // namespace eros::llm::detail
