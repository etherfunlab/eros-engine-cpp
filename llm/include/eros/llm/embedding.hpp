// SPDX-License-Identifier: MIT
#pragma once

// Embedding routing: the OpenRouter-compatible embeddings client and the read/write
// `EmbeddingRouter` facade.

#include "eros/llm/error.hpp"
#include "eros/llm/http_client.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/voyage.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace eros::llm::detail {
struct EmbeddingProbe;
} // namespace eros::llm::detail

namespace eros::llm::embedding {

// The built-in OpenRouter embeddings endpoint. A deployment overrides it through
// `[providers].openrouter.embeddings`.
inline constexpr std::string_view OPENROUTER_EMBEDDINGS_URL =
    "https://openrouter.ai/api/v1/embeddings";

// The OpenRouter-compatible embeddings client, which also serves any `[providers]` entry's
// `embeddings` URL: the third-party contract is exactly this wire. It sends no `input_type`: the
// query/document optimisation is Voyage-native. A copy shares its connection pool; the client is
// built with reqwest's defaults.
class EmbedHttpClient {
public:
  EmbedHttpClient(std::string base_url, std::string api_key, http::HeaderMap headers,
                  std::string model);

  [[nodiscard]] boost::asio::awaitable<std::expected<std::vector<float>, LlmError>>
  embed_one(std::string text) const;

  // Empty input is an empty answer without a request.
  [[nodiscard]] boost::asio::awaitable<std::expected<std::vector<std::vector<float>>, LlmError>>
  embed_batch(std::vector<std::string> texts) const;

private:
  friend struct detail::EmbeddingProbe;

  static boost::asio::awaitable<std::expected<std::vector<float>, LlmError>>
  embed_single(EmbedHttpClient self, std::string text);
  static boost::asio::awaitable<std::expected<std::vector<std::vector<float>>, LlmError>>
  post(EmbedHttpClient self, std::vector<std::string> texts);

  http::Client http_;
  std::string base_url_;
  std::string api_key_;
  http::HeaderMap headers_;
  std::string model_;
};

// The read/write embedding facade. `read` serves `embed_query` (the per-turn recall path); `write`
// serves `embed_document` and `embed_documents` (the storage paths). Both point at the same backend
// unless `model_read` and `model_write` split them.
class EmbeddingRouter {
public:
  // The production constructor, over the real environment. Call it after
  // `ModelConfig::validate_providers` passed.
  static std::expected<EmbeddingRouter, LlmError>
  from_config(const model_config::ModelConfig& config);

  // The testable core: `env` stands for `std::env::var`.
  static std::expected<EmbeddingRouter, LlmError>
  from_config_with(const model_config::ModelConfig& config,
                   const std::function<std::optional<std::string>(std::string_view)>& env);

  // Embeds a recall query (read backend; Voyage `input_type: "query"`).
  [[nodiscard]] boost::asio::awaitable<std::expected<std::vector<float>, LlmError>>
  embed_query(std::string text) const;

  // Embeds one document for storage (write backend).
  [[nodiscard]] boost::asio::awaitable<std::expected<std::vector<float>, LlmError>>
  embed_document(std::string text) const;

  // Embeds a batch of documents for storage (write backend, in order; empty input short-circuits).
  [[nodiscard]] boost::asio::awaitable<std::expected<std::vector<std::vector<float>>, LlmError>>
  embed_documents(std::vector<std::string> texts) const;

private:
  friend struct detail::EmbeddingProbe;

  // One embedding backend: native Voyage (keeps `input_type`) or the OpenRouter-compatible wire
  // (no query/document distinction).
  using Backend = std::variant<voyage::VoyageClient, EmbedHttpClient>;

  EmbeddingRouter(Backend read, Backend write);

  Backend read_;
  Backend write_;
};

} // namespace eros::llm::embedding
