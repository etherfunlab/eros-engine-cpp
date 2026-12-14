// SPDX-License-Identifier: MIT
#pragma once

// Voyage embedding client: multilingual text to a 512-dimension vector.
// Docs: https://docs.voyageai.com/reference/embeddings-api

#include "eros/llm/error.hpp"
#include "eros/llm/http_client.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace eros::llm::voyage {

inline constexpr std::size_t EMBEDDING_DIM = 512;

// A copy shares its connection pool. The client is built with reqwest's defaults (no connect
// timeout, 90 s pool idle timeout, proxies from the environment, the default redirect policy).
class VoyageClient {
public:
  // Voyage's canonical URL and the default model, `voyage-4-lite`.
  explicit VoyageClient(std::string api_key);

  // Test constructor: points the client at a mock server. Production code uses the constructor,
  // which pins Voyage's canonical URL.
  static VoyageClient with_base_url(std::string api_key, std::string base_url);

  // Sets the model from `[tasks.embedding]`.
  [[nodiscard]] VoyageClient with_model(std::string model) &&;

  // Embeds a single document (`input_type` "document").
  [[nodiscard]] boost::asio::awaitable<std::expected<std::vector<float>, LlmError>>
  embed_document(std::string text) const;

  // Embeds a query (`input_type` "query"), optimised for retrieval.
  [[nodiscard]] boost::asio::awaitable<std::expected<std::vector<float>, LlmError>>
  embed_query(std::string text) const;

  // Embeds a batch of documents in one HTTP call, in order. Empty input is an empty answer without
  // a request.
  [[nodiscard]] boost::asio::awaitable<std::expected<std::vector<std::vector<float>>, LlmError>>
  embed_documents(std::vector<std::string> texts) const;

private:
  VoyageClient(std::string api_key, std::string base_url);

  static boost::asio::awaitable<std::expected<std::vector<float>, LlmError>>
  embed_internal(VoyageClient self, std::string text, std::string input_type);
  static boost::asio::awaitable<std::expected<std::vector<std::vector<float>>, LlmError>>
  embed_many(VoyageClient self, std::vector<std::string> texts);

  http::Client http_;
  std::string api_key_;
  std::string base_url_;
  std::string model_;
};

// The PostgreSQL pgvector text form, `[0.100000,0.200000]`: every element as Rust's `{:.6}` writes
// an `f32`.
std::string format_vector(std::span<const float> embedding);

} // namespace eros::llm::voyage
