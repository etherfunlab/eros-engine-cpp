// SPDX-License-Identifier: MIT
// `embedding.*`: the OpenRouter-compatible embeddings client and the read/write router. The shapes
// are described in `tools/llm-golden/src/ops/embedding.rs`.

#include "eros/llm/embedding.hpp"

#include "support/case_config.hpp"
#include "support/embedding_case.hpp"
#include "support/golden_runner.hpp"
#include "support/llm_error_recipe.hpp"

#include <boost/asio/io_context.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::testing {

namespace {

using core::Value;

http::HeaderMap headers_of(const Value& input) {
  http::HeaderMap headers;
  if (input.contains("headers")) {
    for (const Value& pair : input.at("headers")) {
      headers.append(pair.at(0).get<std::string>(), pair.at(1).get<std::string>());
    }
  }
  return headers;
}

OpResult embed_client(const Value& input, bool batch) {
  boost::asio::io_context io;
  const embedding::EmbedHttpClient client{input.at("base_url").get<std::string>(),
                                          input.at("api_key").get<std::string>(), headers_of(input),
                                          input.at("model").get<std::string>()};
  if (batch) {
    return embedding_outcome(run_embedding(io, client.embed_batch(texts_of(input))));
  }
  return embedding_outcome(
      run_embedding(io, client.embed_one(input.at("text").get<std::string>())));
}

// The environment of `{"vars": {name: value}}`.
std::function<std::optional<std::string>(std::string_view)> vars_of(const Value& input) {
  Value vars = input.contains("vars") ? input.at("vars") : Value::object();
  return [vars = std::move(vars)](std::string_view name) -> std::optional<std::string> {
    const auto found = vars.find(std::string{name});
    if (found == vars.end() || !found->is_string()) {
      return std::nullopt;
    }
    return found->get<std::string>();
  };
}

OpResult built_outcome(const std::expected<embedding::EmbeddingRouter, LlmError>& built) {
  if (!built) {
    return llm_error_outcome(built.error());
  }
  return ok(Value("Ok"));
}

enum class Call : std::uint8_t { Query, Document, Documents };

OpResult embed_router(const Value& input, Call call) {
  boost::asio::io_context io;
  const auto router =
      embedding::EmbeddingRouter::from_config_with(config_of(input), vars_of(input));
  if (!router) {
    return llm_error_outcome(router.error());
  }
  switch (call) {
  case Call::Query:
    return embedding_outcome(
        run_embedding(io, router->embed_query(input.at("text").get<std::string>())));
  case Call::Document:
    return embedding_outcome(
        run_embedding(io, router->embed_document(input.at("text").get<std::string>())));
  case Call::Documents:
    return embedding_outcome(run_embedding(io, router->embed_documents(texts_of(input))));
  }
  throw std::invalid_argument("no such call");
}

OpTable embedding_ops() {
  OpTable ops;
  ops["embedding.constants"] = [](const Value&, CaseContext&) {
    return ok(Value::object(
        {{"OPENROUTER_EMBEDDINGS_URL", std::string{embedding::OPENROUTER_EMBEDDINGS_URL}}}));
  };
  ops["embedding.EmbedHttpClient::embed_one"] = [](const Value& input, CaseContext&) {
    return embed_client(input, false);
  };
  ops["embedding.EmbedHttpClient::embed_batch"] = [](const Value& input, CaseContext&) {
    return embed_client(input, true);
  };
  ops["embedding.EmbeddingRouter::from_config_with"] = [](const Value& input, CaseContext&) {
    return built_outcome(
        embedding::EmbeddingRouter::from_config_with(config_of(input), vars_of(input)));
  };
  ops["embedding.EmbeddingRouter::from_config"] = [](const Value& input, CaseContext&) {
    return built_outcome(embedding::EmbeddingRouter::from_config(config_of(input)));
  };
  ops["embedding.EmbeddingRouter::embed_query"] = [](const Value& input, CaseContext&) {
    return embed_router(input, Call::Query);
  };
  ops["embedding.EmbeddingRouter::embed_document"] = [](const Value& input, CaseContext&) {
    return embed_router(input, Call::Document);
  };
  ops["embedding.EmbeddingRouter::embed_documents"] = [](const Value& input, CaseContext&) {
    return embed_router(input, Call::Documents);
  };
  return ops;
}

} // namespace

TEST_CASE("golden::embedding") { run_area("embedding", embedding_ops()); }

} // namespace eros::llm::testing
